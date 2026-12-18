/**
 Copyright (c) 2025 Stappler Team <admin@stappler.org>

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 **/

#include "XL2dVkParticlePass.h"
#include "SPMemory.h"
#include "SPPlatform.h"
#include "SPValid.h"
#include "XL2d.h"
#include "XL2dCommandList.h"
#include "XL2dConfig.h"
#include "XL2dParticleSystem.h"
#include "XL2dFrameContext.h"
#include "XLCoreAttachment.h"
#include "XLCoreEnum.h"
#include "XLCoreInfo.h"
#include "XLCoreQueueData.h"
#include "XLVk.h"
#include "XLVkAllocator.h"
#include "XLVkAttachment.h"
#include "XLVkDevice.h"
#include "XLVkDeviceQueue.h"
#include "glsl/XL2dShaders.h"
#include "glsl/include/XL2dGlslParticleSim.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::basic2d::vk {

// The shader reads the frame data with the std430 layout; the size carries explicit padding to
// the vec4 alignment, the stride of the frame array the shader indexes - a bare trailing vec2
// would end the member-wise size at 152 while this sizeof rounds to 160
static_assert(sizeof(ParticleFrameData) == 160
		&& __builtin_offsetof(ParticleFrameData, feedbackPointer) == 88
		&& __builtin_offsetof(ParticleFrameData, nodeVelocity) == 144);

// TransferSrc: a resized emitter copies its particles out of the old buffer
static constexpr auto s_particleBufferUsage = core::BufferUsage::ShaderDeviceAddress
		| core::BufferUsage::StorageBuffer | core::BufferUsage::TransferSrc;

bool ParticlePass::isFeedbackPipelineEnabled() {
	static const bool enabled = [] {
		auto v = ::getenv("XL_PARTICLE_FEEDBACK");
		return v && StringView(v) != "0" && StringView(v) != "";
	}();
	return enabled;
}

const ParticleSystemRenderInfo *ParticleEmitterAttachmentHandle::getEmitterRenderInfo(
		uint64_t id) const {
	auto it = _emittersIndexes.find(id);
	if (it != _emittersIndexes.end()) {
		return it->second;
	}
	return nullptr;
}

uint32_t ParticleEmitterAttachmentHandle::enumerateDirtyDescriptors(const PassHandle &,
		const PipelineDescriptor &, const core::DescriptorBinding &binding,
		const Callback<void(uint32_t)> &cb) const {
	uint32_t ret = 0;
	uint32_t idx = 0;
	for (auto &it : _buffers) {
		if (it.dirty || it.buffer != binding.get(idx).data
				|| it.buffer->getObjectData().handle != binding.get(idx).object) {
			cb(idx);
			++ret;
		}
		++idx;
	}
	return ret;
}

void ParticleEmitterAttachmentHandle::enumerateAttachmentObjects(
		const Callback<void(core::Object *, const core::SubresourceRangeInfo &)> &cb) {
	using namespace core;
	if (_vertices) {
		cb(_vertices.get(), SubresourceRangeInfo(ObjectType::Buffer, 0, _vertices->getSize()));
	}
	if (_commands) {
		cb(_commands.get(), SubresourceRangeInfo(ObjectType::Buffer, 0, _commands->getSize()));
	}
}

void ParticleEmitterAttachmentHandle::finalize(FrameQueue &queue, bool successful) {
	if (!successful && _data) {
		_data->invalidate(_frameEmitters);
	}
	BufferAttachmentHandle::finalize(queue, successful);
}

static void ParticlePersistentData_initParticles(uint8_t *ptr, uint32_t first, uint32_t count,
		const ParticleSystemData *s) {
	::__sprt_memset(ptr, 0, count * sizeof(ParticleData));

	auto particle = reinterpret_cast<ParticleData *>(ptr);

	if (s->hasSeed) {
		// Derived from the index alone, so a grown buffer gets the same tail as a fresh one
		for (uint32_t i = 0; i < count; ++i) {
			glsl::particleSeedRng(particle->rng, s->seed, first + i);
			++particle;
		}
	} else {
		Vector<glsl::pcg16_state_t> randomdata;
		randomdata.resize(count);
		valid::makeRandomBytes(reinterpret_cast<uint8_t *>(randomdata.data()),
				randomdata.size() * sizeof(glsl::pcg16_state_t));

		for (uint32_t i = 0; i < count; ++i) {
			// Note - do not set values directly, use GLSL-compatible function
			glsl::pcg16_srandom_r(particle->rng, randomdata[i].state, randomdata[i].inc);
			++particle;
		}
	}
}

static uint32_t ParticlePersistentData_phaseSeed(const ParticleSystemData *s) {
	if (s->hasSeed) {
		return s->seed;
	}

	uint32_t seed = 0;
	valid::makeRandomBytes(reinterpret_cast<uint8_t *>(&seed), sizeof(seed));
	return seed;
}

static void ParticlePersistentData_addStaging(DeviceMemoryPool *pool,
		Vector<ParticlePersistentData::StagingData> &staging, Buffer *target, VkDeviceSize size,
		VkDeviceSize offset, const Callback<void(uint8_t *, VkDeviceSize)> &cb) {
	auto stage = pool->spawn(AllocationUsage::DeviceLocalHostVisible,
			BufferInfo(core::ForceBufferUsage(core::BufferUsage::TransferSrc), size));

	stage->map(cb, DeviceMemoryAccess::Flush);

	staging.emplace_back(ParticlePersistentData::StagingData{
		pool,
		move(stage),
		0,
		target,
		offset,
		size,
	});
}

Rc<Buffer> ParticlePersistentData::allocate(DeviceMemoryPool *pool, core::BufferUsage usage,
		VkDeviceSize size) {
	auto alloc = pool->getAllocator();
	auto buffer = alloc->preallocate(BufferInfo(usage, size));
	Buffer *buffers[] = {buffer.get()};
	alloc->emplaceObjects(AllocationUsage::DeviceLocal, SpanView<Image *>(), makeSpanView(buffers));
	return buffer;
}

void ParticlePersistentData::update(DeviceMemoryPool *pool, FrameContextHandle2d *ctx,
		Vector<FrameEmitter> &frameEmitters, Vector<StagingData> &staging) {
	auto client = ctx->client.get();

	auto it = _emitters.begin();
	while (it != _emitters.end()) {
		if (it->second.client == client && it->second.windowId == ctx->windowId) {
			auto v = ctx->particleEmitters.find(it->first);
			if (v == ctx->particleEmitters.end() || v->second.system->data.count == 0) {
				it = _emitters.erase(it);
				continue;
			}
		}
		++it;
	}

	// Frames of a queue get their order here, on the loop thread, whatever order they complete in
	++_frameSequence;

	uint32_t vertexOffset = 0;
	for (auto &info : ctx->particleEmitters) {
		auto s = info.second.system.get();
		if (s->data.count == 0) {
			continue;
		}

		auto eIt = _emitters.find(info.first);
		if (eIt == _emitters.end()) {
			EmitterData e;
			e.id = info.first;
			e.clock = ctx->clock;
			e.emitter = allocate(pool, core::BufferUsage::ShaderDeviceAddress,
					sizeof(ParticleEmitterData));
			e.particles =
					allocate(pool, s_particleBufferUsage, sizeof(ParticleData) * s->data.count);
			e.count = s->data.count;
			e.phaseSeed = ParticlePersistentData_phaseSeed(s);
			e.systemId = s->systemId;
			e.paramsGeneration = s->paramsGeneration;
			e.restartGeneration = s->restartGeneration;
			e.defaultSize = info.second.defaultSize;

			++_particleAllocations;
			log::source().debug("vk::ParticlePass", "emitter ", e.id, ": spawn, count ", e.count,
					", particle buffers allocated: ", _particleAllocations);

			eIt = _emitters.emplace(info.first, move(e)).first;
		} else {
			auto &e = eIt->second;
			const bool restart =
					e.systemId != s->systemId || e.restartGeneration != s->restartGeneration
					|| e.systemData->hostDriven != s->hostDriven;

			if (e.count != s->data.count) {
				auto particles =
						allocate(pool, s_particleBufferUsage, sizeof(ParticleData) * s->data.count);

				auto persist = sprt::min(sprt::min(e.count, s->data.count), e.initStart);
				if (restart || s->hostDriven) {
					persist = 0;
				}

				if (persist > 0) {
					staging.emplace_back(StagingData{
						nullptr,
						e.particles,
						0,
						particles,
						0,
						persist * sizeof(ParticleData),
					});
				}

				++_particleAllocations;
				log::source().debug("vk::ParticlePass", "emitter ", e.id, ": resize ", e.count,
						"->", s->data.count,
						", particle buffers allocated: ", _particleAllocations);

				e.particles = move(particles);
				e.initStart = persist;
				e.count = s->data.count;
				e.needsEmitterUpload = true;
			} else if (restart) {
				e.initStart = 0;
				log::source().debug("vk::ParticlePass", "emitter ", e.id, ": restart");
			}

			if (restart) {
				e.frame = 0;
				e.cycle = 0;
				e.clock = ctx->clock;
				e.phaseSeed = ParticlePersistentData_phaseSeed(s);
			}

			if (e.systemId != s->systemId || e.paramsGeneration != s->paramsGeneration
					|| e.defaultSize != info.second.defaultSize) {
				if (!e.needsEmitterUpload) {
					log::source().debug("vk::ParticlePass", "emitter ", e.id, ": params");
				}
				e.needsEmitterUpload = true;
			}

			e.systemId = s->systemId;
			e.paramsGeneration = s->paramsGeneration;
			e.restartGeneration = s->restartGeneration;
			e.defaultSize = info.second.defaultSize;
		}

		auto &e = eIt->second;
		e.client = client;
		e.windowId = ctx->windowId;
		e.systemData = s;

		FrameEmitter frame;

		// The host-driven schedule, Vfx-3: the host's own scheduler owns the step, so the pass
		// reads no clock and pays no steps - the update dispatch runs in its nframes-zero
		// shape, aging nothing and rewriting the vertex seats from the particles the host
		// published. The host's cycle/genframe seat the draw the way the pass's own words
		// would: the newest word the lifetime slot rotation and the strip walk read answers
		// the frame the host stands at, not the zero a never-advanced clock would hold. The
		// particle buffer rides its own generation - the publish's, never paramsGeneration -
		// so a frame's staging is the particles' bytes alone
		bool stageHost = false;
		if (s->hostDriven) {
			e.frame = s->hostGenframe;
			e.cycle = s->hostCycle;
			glsl::particleAdvanceFrame(e.frame, e.cycle, glsl::particleCycleFrames(s->data), 0);

			if (e.initStart < e.count || e.particlesGeneration != s->particlesGeneration) {
				ParticlePersistentData_addStaging(pool, staging, e.particles,
						sizeof(ParticleData) * s->data.count, 0,
						[&](uint8_t *ptr, VkDeviceSize size) {
					if (s->hostParticles.size() >= e.count) {
						::__sprt_memcpy(ptr, s->hostParticles.data(), size);
					} else {
						// Until a complete snapshot arrives all particles are dead.
						::__sprt_memset(ptr, 0, size);
					}
				});
				e.particlesGeneration = s->particlesGeneration;
				e.initStart = e.count;
				stageHost = true;
			}
		}

		frame.uploads = e.needsEmitterUpload || e.initStart < e.count || stageHost;

		writeUploads(pool, e, info.second, staging);

		auto framesInGen = glsl::particleCycleFrames(s->data);

		// a shortened cycle leaves the position past its end
		glsl::particleAdvanceFrame(e.frame, e.cycle, framesInGen, 0);

		frame.id = e.id;
		frame.emitter = e.emitter;
		frame.particles = e.particles;
		frame.extraData = e.extraData;
		frame.systemData = s;
		frame.renderInfo = &info.second;
		frame.framesInGen = framesInGen;
		frame.genframe = e.frame;
		frame.cycle = e.cycle;
		frame.seed = e.phaseSeed;
		frame.vertexOffset = vertexOffset;

		if (s->hostDriven) {
			// no clock, no steps: the host paid them, and the publish says how many
			frame.nframes = 0;
		} else {
			// a frame built before the latest one (a screenshot, another window) simulates nothing
			frame.nframes = glsl::particleAdvanceClock(e.clock, ctx->clock, s->data.frameInterval,
					info.second.maxFramesPerCall);

			glsl::particleAdvanceFrame(e.frame, e.cycle, framesInGen, frame.nframes);
		}

		frame.sequence = _frameSequence;
		frame.restartGeneration = e.restartGeneration;
		frame.nextCycle = e.cycle;
		frame.nextGenframe = e.frame;

		vertexOffset += e.count * glsl::particleVertexSeats(s->data);
		frameEmitters.emplace_back(move(frame));
	}
}

void ParticlePersistentData::writeUploads(DeviceMemoryPool *pool, EmitterData &e,
		const ParticleSystemRenderInfo &info, Vector<StagingData> &staging) {
	auto s = e.systemData.get();

	if (e.needsEmitterUpload) {
		auto extraSize = s->getExtraDataSize();
		if (!e.extraData || e.extraData->getSize() != extraSize) {
			e.extraData = allocate(pool, core::BufferUsage::ShaderDeviceAddress, extraSize);
		}

		ParticleEmitterData data = s->data;
		data.emissionData = UVec2::convertFromPacked(e.extraData->getDeviceAddress());
		if (data.sizeValue == 0.0f) {
			ParticleSystemData::writeParticleSize(data, info.defaultSize);
		}

		ParticlePersistentData_addStaging(pool, staging, e.extraData, extraSize, 0,
				[&](uint8_t *ptr, VkDeviceSize size) { s->writeExtraData(ptr, size, data); });

		ParticlePersistentData_addStaging(pool, staging, e.emitter, sizeof(ParticleEmitterData), 0,
				[&](uint8_t *ptr, VkDeviceSize size) {
			::__sprt_memcpy(ptr, &data, sizeof(ParticleEmitterData));
		});

		e.needsEmitterUpload = false;
	}

	// A host-driven emitter's buffer is the host's own state: the rng seeding below would
	// stage a fresh buffer the host's publish overwrites in the same frame, so the host
	// upload is the only initialization this emitter pays
	if (!s->hostDriven && e.initStart < e.count) {
		auto first = e.initStart;
		auto n = e.count - first;
		glsl::pcg16_state_t firstRng;
		ParticlePersistentData_addStaging(pool, staging, e.particles, n * sizeof(ParticleData),
				first * sizeof(ParticleData), [&](uint8_t *ptr, VkDeviceSize size) {
			ParticlePersistentData_initParticles(ptr, first, n, s);
			firstRng = reinterpret_cast<ParticleData *>(ptr)->rng;
		});

		log::source().debug("vk::ParticlePass", "emitter ", e.id, ": init particles ", first, "..",
				e.count, s->hasSeed ? " seeded" : "", ", rng[", first, "] = ", firstRng.state, ":",
				firstRng.inc);

		e.initStart = e.count;
	}
}

void ParticlePersistentData::invalidate(SpanView<FrameEmitter> emitters) {
	for (auto &it : emitters) {
		if (!it.uploads) {
			continue;
		}

		auto eIt = _emitters.find(it.id);
		if (eIt != _emitters.end() && eIt->second.particles == it.particles) {
			eIt->second.needsEmitterUpload = true;
			eIt->second.initStart = 0;
			// a host-driven frame's lost particle staging replays the same way: 0 is the
			// never-staged generation the next frame stages against
			eIt->second.particlesGeneration = 0;
		}
	}
}

bool ParticleEmitterAttachment::init(AttachmentBuilder &builder) {
	if (!BufferAttachment::init(builder,
				BufferInfo(core::BufferUsage::StorageBuffer, core::PassType::Compute))) {
		return false;
	}

	_data = Rc<ParticlePersistentData>::alloc();

	builder.setInputValidationCallback([](const core::AttachmentInputData *) { return true; });

	_frameHandleCallback = [&](Attachment &a, const FrameQueue &q) -> Rc<AttachmentHandle> {
		return Rc<ParticleEmitterAttachmentHandle>::create(a, q);
	};

	builder.setInputSubmissionCallback(
			[&](FrameQueue &q, AttachmentHandle &handle, core::AttachmentInputData *d,
					Function<void(bool)> &&cb) {
		handleInput(q, static_cast<ParticleEmitterAttachmentHandle &>(handle), d, sp::move(cb));
	});

	return true;
}

void ParticleEmitterAttachment::handleInput(FrameQueue &q, ParticleEmitterAttachmentHandle &handle,
		core::AttachmentInputData *d, Function<void(bool)> &&complete) {
	auto dFrame = q.getFrame().get_cast<DeviceFrameHandle>();

	// The frame can be gone by now: with dependencies, submitInput defers this callback keeping
	// only the FrameQueue, and FrameQueue::tryReleaseFrame() drops _frame once everything finalized
	// (common during shutdown).
	if (!d || !dFrame) {
		complete(false);
		return;
	}

	// Without dynamic indexing the pass never runs, and uploads staged for it would be lost
	auto dev = static_cast<xenolith::vk::Device *>(dFrame->getDevice());
	if (!dev->hasDynamicIndexedBuffers()) {
		complete(true);
		return;
	}

	auto ctx = static_cast<FrameContextHandle2d *>(d);
	auto pool = dFrame->getMemPool(nullptr);

	_data->update(pool, ctx, handle._frameEmitters, handle._staging);

	if (!handle._frameEmitters.empty()) {
		size_t nVertexes = 0;
		for (auto &it : handle._frameEmitters) {
			nVertexes += size_t(it.systemData->data.count)
					* glsl::particleVertexSeats(it.systemData->data);
		}

		handle._vertices = pool->spawn(AllocationUsage::DeviceLocal,
				BufferInfo(core::BufferUsage::ShaderDeviceAddress, core::BufferUsage::TransferDst,
						sizeof(Vertex) * nVertexes));

		handle._commands = pool->spawn(AllocationUsage::DeviceLocal,
				BufferInfo(core::BufferUsage::ShaderDeviceAddress,
						core::BufferUsage::IndirectBuffer, core::BufferUsage::TransferDst,
						sizeof(ParticleIndirectCommand) * handle._frameEmitters.size()));

		handle._data = _data;

		uint32_t index = 0;
		for (auto &it : handle._frameEmitters) {
			auto fIt = ctx->particleEmitters.find(it.id);
			fIt->second.index = index;
			handle._emittersIndexes.emplace(it.id, &fIt->second);
			handle.addBufferView(it.particles);
			++index;
		}
	}

	complete(true);
}

bool ParticlePass::init(Queue::Builder &queueBuilder, QueuePassBuilder &passBuilder,
		const AttachmentData *outVertexes) {
	using namespace core;

	_emitters = outVertexes;

	auto particlesData = passBuilder.addAttachment(_emitters,
			AttachmentDependencyInfo::make(PipelineStage::ComputeShader | PipelineStage::Transfer,
					AccessType::ShaderWrite | AccessType::TransferWrite));

	auto layout = passBuilder.addDescriptorLayout("ParticleLayout",
			[&](PipelineLayoutBuilder &layoutBuilder) {
		layoutBuilder.addSet([&](DescriptorSetBuilder &set) {
			set.addDescriptorArray(particlesData, config::ParticleBufferArraySize,
					DescriptorFlags::UpdateAfterBind | DescriptorFlags::PartiallyBound);
		});
	});

	// clang-format off
	passBuilder.addSubpass([&](SubpassBuilder &subpassBuilder) {
		auto particleUpdateComp =
				queueBuilder.addProgramByRef("ParticleUpdateComp", shaders::ParticleUpdateComp);

		subpassBuilder.addComputePipeline(UpdatePipelineName, layout->defaultFamily,
			SpecializationInfo(
				particleUpdateComp,
				mem_pool::Vector<SpecializationConstant>{
					SpecializationConstant(config::ParticleBufferArraySize)
				}
			)
		);

		if (isFeedbackPipelineEnabled()) {
			// Constant ids follow the list: 0 - BUFFERS_ARRAY_SIZE, 1 - ENABLE_FEEDBACK
			subpassBuilder.addComputePipeline(UpdateFeedbackPipelineName, layout->defaultFamily,
				SpecializationInfo(
					particleUpdateComp,
					mem_pool::Vector<SpecializationConstant>{
						SpecializationConstant(config::ParticleBufferArraySize),
						SpecializationConstant(1)
					}
				)
			);
		}

		subpassBuilder.setCommandsCallback([this] (FrameQueue &frame, const SubpassData &subpass, core::CommandBuffer &buf) {
			recordCommandBuffer(subpass, frame, buf);
		});
	});
	// clang-format on

	passBuilder.setAvailabilityChecker([this](const FrameQueue &queue, const QueuePassData &) {
		auto *dev = static_cast<xenolith::vk::Device *>(queue.getFrame()->getDevice());
		if (!dev->hasDynamicIndexedBuffers()) {
			return false;
		}

		auto fHandle = queue.getAttachment(_emitters);
		auto aHandle = fHandle->handle.get_cast<ParticleEmitterAttachmentHandle>();

		return aHandle->hasInput();
	});

	if (!QueuePass::init(passBuilder)) {
		return false;
	}

	return true;
}

void ParticlePass::prepare(core::Device &dev) {
	auto &vkDev = static_cast<xenolith::vk::Device &>(dev);
	if (vkDev.hasDynamicIndexedBuffers()) {
		return;
	}

	log::source().info("vk::ParticlePass",
			"shaderStorageBufferArrayDynamicIndexing unsupported; "
			"ParticleUpdateComp pipeline disabled");

	for (auto &subpass : _data->subpasses) {
		const_cast<core::SubpassData *>(subpass)->computePipelines.clear();
	}
	for (auto &layout : _data->pipelineLayouts) {
		const_cast<core::PipelineLayoutData *>(layout)->computePipelines.clear();
		if (layout->defaultFamily) {
			const_cast<core::PipelineFamilyData *>(layout->defaultFamily)->computePipelines.clear();
		}
		for (auto &family : layout->families) {
			const_cast<core::PipelineFamilyData *>(family)->computePipelines.clear();
		}
	}
	if (auto *q = const_cast<core::QueueData *>(_data->queue)) {
		q->computePipelines.erase(UpdatePipelineName);
		q->computePipelines.erase(UpdateFeedbackPipelineName);
		q->programs.erase("ParticleUpdateComp");
	}
}

void ParticlePass::recordCommandBuffer(const core::SubpassData &subpass, core::FrameQueue &queue,
		core::CommandBuffer &cbuf) {
	auto dFrame = queue.getFrame().get_cast<DeviceFrameHandle>();
	auto memPool = dFrame->getMemPool(nullptr);

	auto &buf = static_cast<vk::CommandBuffer &>(cbuf);
	const bool feedback = isFeedbackPipelineEnabled();
	auto pipelineIt = subpass.computePipelines.find(
			feedback ? UpdateFeedbackPipelineName : UpdatePipelineName);
	if (pipelineIt == subpass.computePipelines.end()) {
		return;
	}

	auto fHandle = queue.getAttachment(_emitters);

	auto aHandle = fHandle->handle.get_cast<ParticleEmitterAttachmentHandle>();
	auto emitters = aHandle->getFrameEmitters();

	auto transferIndirectBuffer = memPool->spawn(AllocationUsage::DeviceLocalHostVisible,
			BufferInfo(core::ForceBufferUsage(core::BufferUsage::TransferSrc),
					aHandle->getCommands()->getSize()));

	// Every emitter draws its own range: its own vertex seats per particle - the quad's six or
	// the ring's own count - dead ones degenerate
	transferIndirectBuffer->map([&](uint8_t *buf, VkDeviceSize bufSize) {
		auto target = reinterpret_cast<ParticleIndirectCommand *>(buf);
		for (auto &e : emitters) {
			target->vertexCount = e.systemData->data.count
					* glsl::particleVertexSeats(e.systemData->data);
			target->instanceCount = 1;
			target->firstVertex = e.vertexOffset;
			target->firstInstance = 0;
			++target;
		}
	}, DeviceMemoryAccess::Flush);

	auto frameData = memPool->spawn(AllocationUsage::DeviceLocalHostVisible,
			BufferInfo(core::ForceBufferUsage(core::BufferUsage::ShaderDeviceAddress),
					sizeof(ParticleFrameData) * emitters.size()));

	Vector<BufferMemoryBarrier> barriers;

	auto indirectBuffer = aHandle->getCommands();

	buf.cmdCopyBuffer(transferIndirectBuffer, indirectBuffer);

	barriers.emplace_back(BufferMemoryBarrier(indirectBuffer, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT));

	for (auto &it : aHandle->getStaging()) {
		buf.cmdCopyBuffer(it.source, it.target, it.sourceOffset, it.targetOffset, it.size);
		barriers.emplace_back(BufferMemoryBarrier(it.target, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, it.targetOffset, it.size));
	}

	buf.cmdPipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
			barriers);

	buf.cmdGlobalBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
			VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT);

	buf.cmdBindPipelineWithDescriptors((*pipelineIt), 0);

	// Counter records of the emitters that report back, by frame emitter index
	Vector<Rc<Buffer>> feedbackRecords;
	feedbackRecords.resize(emitters.size());
	if (feedback) {
		for (size_t i = 0; i < emitters.size(); ++i) {
			auto &e = emitters[i];
			if (!e.renderInfo->feedback) {
				continue;
			}
			feedbackRecords[i] = memPool->spawn(AllocationUsage::DeviceLocalHostVisible,
					BufferInfo(core::ForceBufferUsage(core::BufferUsage::ShaderDeviceAddress),
							sizeof(ParticleFeedbackRecord) * e.systemData->data.count));
			feedbackRecords[i]->map([&](uint8_t *ptr, VkDeviceSize size) {
				::__sprt_memset(ptr, 0, size);
			}, DeviceMemoryAccess::Flush);
		}
	}

	frameData->map([&](uint8_t *ptr, VkDeviceSize) {
		auto target = reinterpret_cast<ParticleFrameData *>(ptr);
		uint32_t bufferIndex = 0;
		for (auto &e : emitters) {
			::__sprt_memset(target, 0, sizeof(ParticleFrameData));
			target->emitterPointer = UVec2::convertFromPacked(buf.bindBufferAddress(e.emitter));
			target->vertexOffset = e.vertexOffset;
			target->particleBufferIndex = bufferIndex;
			target->materialIndex = e.renderInfo->material | e.renderInfo->transform << 16;
			target->framesInGen = e.framesInGen;
			target->genframe = e.genframe;
			target->nframes = e.nframes;
			target->cycle = e.cycle;
			target->seed = e.seed;
			target->dt = e.systemData->data.dt;

			auto &m = e.renderInfo->nodeToScene.m;
			target->transformX = Vec4(m[0], m[4], m[12], 0.0f);
			target->transformY = Vec4(m[1], m[5], m[13], 0.0f);
			target->transformRotation = sprt::atan2(m[1], m[0]);
			target->transformScale = sprt::sqrt(sprt::fabs(m[0] * m[5] - m[4] * m[1]));
			target->nodeVelocity = e.renderInfo->nodeVelocity;
			target->maskShape = e.renderInfo->maskShape;

			auto &rect = e.renderInfo->textureRect;
			target->textureRect =
					Vec4(rect.origin.x, rect.origin.y, rect.size.width, rect.size.height);
			auto &color = e.renderInfo->color;
			target->nodeColor = Vec4(color.r, color.g, color.b, color.a);
			target->hFrames = e.renderInfo->frameGrid.x;
			target->vFrames = e.renderInfo->frameGrid.y;

			// the last step this frame simulates, or the last one simulated before it
			auto lastStep = (e.genframe + e.nframes + e.framesInGen - 1) % e.framesInGen;
			target->newest = glsl::particleNewest(e.systemData->data.count,
					e.systemData->data.explosiveness, e.systemData->data.interval,
					e.systemData->data.dt, e.framesInGen, lastStep);

			// the extra data is reached through the emitter data, keep it alive with the commands
			buf.bindBufferAddress(e.extraData);

			if (auto &records = feedbackRecords[bufferIndex]) {
				target->feedbackPointer = UVec2::convertFromPacked(buf.bindBufferAddress(records));
			}

			++target;
			++bufferIndex;
		}
	}, DeviceMemoryAccess::Flush);

	ParticleConstantData pcb;
	pcb.frameDataPointer = UVec2::convertFromPacked(buf.bindBufferAddress(frameData));
	pcb.outVerticesPointer =
			UVec2::convertFromPacked(buf.bindBufferAddress(aHandle->getVertices()));
	pcb.stripPass = 0;

	uint32_t emitterIndex = 0;
	for (auto &e : emitters) {
		pcb.emitterIndex = emitterIndex;

		buf.cmdPushConstants(VK_SHADER_STAGE_COMPUTE_BIT, 0,
				BytesView((const uint8_t *)&pcb, sizeof(ParticleConstantData)));
		buf.cmdDispatchPipeline(*pipelineIt, e.systemData->data.count);

		++emitterIndex;
	}

	// The strip's own dispatch, the same program and the same vertex list: the segment a
	// particle owns reads the next particle's standing state, and one dispatch's invocations
	// cannot order their writes for one another, so a barrier between the two dispatches seats
	// what the update wrote before the strip reads it. Only an emitter whose words seat a
	// strip - the plain strip's width word, or the profile ribbon's own word the `ribbon`
	// object carries, Vfx-1: the band's joins read the neighbour particles the same barrier
	// seats - takes the second dispatch. An emitter without either pays nothing, and its
	// quads stand as the update drew them
	auto stripEmitter = [](const ParticleSystemData *s) {
		return glsl::particleNeedsStripPass(s->data);
	};
	bool anyStrip = false;
	for (auto &e : emitters) {
		anyStrip = anyStrip || stripEmitter(e.systemData.get());
	}
	if (anyStrip) {
		buf.cmdGlobalBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
				VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
				VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT);

		pcb.stripPass = 1;
		emitterIndex = 0;
		for (auto &e : emitters) {
			if (stripEmitter(e.systemData.get())) {
				pcb.emitterIndex = emitterIndex;

				buf.cmdPushConstants(VK_SHADER_STAGE_COMPUTE_BIT, 0,
						BytesView((const uint8_t *)&pcb, sizeof(ParticleConstantData)));
				buf.cmdDispatchPipeline(*pipelineIt, e.systemData->data.count);
			}
			++emitterIndex;
		}
	}

	recordFeedback(queue, buf, memPool, emitters, feedbackRecords);

}

void ParticlePass::recordFeedback(core::FrameQueue &queue, vk::CommandBuffer &buf,
		DeviceMemoryPool *memPool, SpanView<ParticlePersistentData::FrameEmitter> emitters,
		SpanView<Rc<Buffer>> feedbackRecords) {
	auto pass = queue.getRenderPass(_data);
	auto fence = (pass && pass->handle) ? pass->handle->getFence() : nullptr;
	if (!fence) {
		return;
	}

	// Snapshots are copied out of the particle buffers after the simulation
	Vector<Rc<Buffer>> snapshots;
	snapshots.resize(emitters.size());

	Vector<BufferMemoryBarrier> barriers;
	for (size_t i = 0; i < emitters.size(); ++i) {
		auto &e = emitters[i];
		if (e.renderInfo->feedback && e.renderInfo->snapshotId && e.renderInfo->snapshotCount) {
			barriers.emplace_back(BufferMemoryBarrier(e.particles,
					VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
					VK_ACCESS_TRANSFER_READ_BIT));
		}
	}

	if (!barriers.empty()) {
		buf.cmdPipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
				0, barriers);
	}

	for (size_t i = 0; i < emitters.size(); ++i) {
		auto &e = emitters[i];
		if (!e.renderInfo->feedback || !e.renderInfo->snapshotId || !e.renderInfo->snapshotCount) {
			continue;
		}
		auto size = sizeof(ParticleData) * e.renderInfo->snapshotCount;
		snapshots[i] = memPool->spawn(AllocationUsage::HostTransitionDestination,
				BufferInfo(core::ForceBufferUsage(core::BufferUsage::TransferDst), size));
		buf.cmdCopyBuffer(e.particles, snapshots[i], 0, 0, size);
	}

	for (size_t i = 0; i < emitters.size(); ++i) {
		auto &e = emitters[i];
		if (!e.renderInfo->feedback) {
			continue;
		}

		ParticleFeedback feedback;
		feedback.sequence = e.sequence;
		feedback.restartGeneration = e.restartGeneration;
		feedback.cycle = e.nextCycle;
		feedback.cycleFrame = e.nextGenframe;
		feedback.framesInGen = e.framesInGen;
		// A host-driven frame simulated no steps of its own: the steps the host's scheduler
		// paid are the publish's own word, the answer the report owes its reader
		feedback.nframes = e.systemData->hostDriven ? e.systemData->hostNframes : e.nframes;

		// Read on the loop thread once the frame's commands have run; the buffers live in the
		// frame's pool, which has to outlive them
		fence->addRelease(
				[pool = Rc<DeviceMemoryPool>(memPool), receiver = e.renderInfo->feedback,
						records = feedbackRecords[i], snapshot = snapshots[i],
						snapshotId = e.renderInfo->snapshotId, count = e.renderInfo->snapshotCount,
						feedback](bool success) mutable {
			if (!success) {
				return;
			}

			if (records) {
				feedback.counters = true;
				records->map([&](uint8_t *ptr, VkDeviceSize size) {
					auto record = reinterpret_cast<const ParticleFeedbackRecord *>(ptr);
					auto n = size / sizeof(ParticleFeedbackRecord);
					for (size_t j = 0; j < n; ++j) {
						feedback.births += record[j].births;
						feedback.steps += record[j].steps;
						feedback.alive += record[j].alive;
					}
				}, DeviceMemoryAccess::Invalidate);
			}

			receiver->deliverFeedback(feedback);

			if (snapshot) {
				ParticleSnapshot result;
				result.feedback = feedback;
				result.particles.resize(count);
				snapshot->map([&](uint8_t *ptr, VkDeviceSize size) {
					::__sprt_memcpy(result.particles.data(), ptr,
							sprt::min(size_t(size), sizeof(ParticleData) * count));
				}, DeviceMemoryAccess::Invalidate);
				receiver->deliverSnapshot(snapshotId, sp::move(result));
			}
		},
				nullptr, "ParticlePass::recordFeedback");
	}
}

} // namespace stappler::xenolith::basic2d::vk
