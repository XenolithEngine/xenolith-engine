/**
Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>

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


namespace detail {

JsonValue resourceQuery(const RequestHead &head) {
	StringView raw(head.query);
	JsonValue result;
	if (raw.starts_with('(')) {
		result = data::serenity::read<memory::StandardInterface>(raw);
	}
	if (raw.starts_with('&')) {
		++raw;
	}
	auto args = UrlView::parseArgs<memory::StandardInterface>(raw, 8 * 1'024);
	if (!args.isDictionary()) {
		return result;
	}
	for (auto &entry : args.asDict()) {
		if (!result.hasValue(entry.first)) {
			result.setValue(sprt::move(entry.second), entry.first);
		}
	}
	return result;
}

StringView resourceOverride(const RequestHead &head, const JsonValue &query) {
	const auto &method = query.getString("METHOD");
	if (head.method == "GET" && method == "DELETE") {
		return "DELETE";
	}
	if (head.method == "POST" && method == "PUT") {
		return "PUT";
	}
	if (head.method == "POST" && method == "PATCH") {
		return "PATCH";
	}
	return {};
}

} // namespace detail

StringView resourceMethodOverride(const RequestHead &head) {
	return detail::resourceOverride(head, detail::resourceQuery(head));
}

namespace {

class ResourceErrors {
public:
	ResourceErrors() : _previous(sprt::exchange(s_resourceErrors, &values)) { }
	~ResourceErrors() { s_resourceErrors = _previous; }

	db::Value values{db::Value::Type::ARRAY};

private:
	db::Value *_previous;
};

} // namespace

class ResourceHandler final : public RequestHandler {
public:
	bool init(const ResourceRoute &route) {
		_route = route;
		return true;
	}

	void setStore(const Rc<FileStore> &store) { _store = store; }

	uint16_t handleBody(BytesView bytes) override { return _upload->feed(bytes); }

	RequestDecision handleHeaders(const RequestHead &head) override {
		_query = detail::resourceQuery(head);
		auto over = detail::resourceOverride(head, _query);
		_method = over.empty() || !_route.legacyMethods ? StringView(head.method) : over;
		if (_method != "POST" && _method != "PUT" && _method != "PATCH") {
			return {0, BodyMode::Bytes};
		}
		StringView type;
		if (!authHeader(head, "content-type", type) || type.empty()) {
			return {415, BodyMode::Bytes};
		}
		auto content = type;
		_type = httpLowercase(httpTrim(httpTake(type, ';')));
		if (_type == "application/json") {
			return {0, BodyMode::Json};
		}
		if (_type == "application/x-www-form-urlencoded") {
			return {0, BodyMode::Form};
		}
		if (_type == "application/cbor" || _type == data::MIME_SERENITY) {
			return {0, BodyMode::Bytes};
		}
		if (!_store || _method == "PATCH" || _type.empty()) {
			return {415, BodyMode::Bytes};
		}
		StringView boundary, name;
		if (_type == "multipart/form-data") {
			while (!type.empty()) {
				auto entry = httpTrim(httpTake(type, ';'));
				if (httpTrim(httpTake(entry, '=')) == "boundary") {
					boundary = httpTrim(entry);
					if (boundary.size() >= 2 && boundary.starts_with('"')
							&& boundary.ends_with('"')) {
						boundary = boundary.sub(1, boundary.size() - 2);
					}
					break;
				}
			}
			if (boundary.empty()) {
				return {400, BodyMode::Bytes};
			}
		} else {
			if (!authHeader(head, "x-file-name", name)) {
				return {400, BodyMode::Bytes};
			}
		}
		_upload = Rc<UploadBatch>::create(_store, boundary, content, name);
		return _upload ? RequestDecision{0, BodyMode::Stream}
					   : RequestDecision{400, BodyMode::Bytes};
	}

	RequestAction handleRequestStep(const Request &request) override {
		const auto &head = request.getHead();
		DbStep step;
		step.maxResultBytes = 1'024 * 1'024;
		const bool cbor = responseFormat(head) == 1;
		auto path = head.path.substr(_route.path.size() == 1 ? 0 : _route.path.size());
		auto input = request.json;
		if (_upload) {
			if (!_prepared) {
				if (auto error = _upload->finish()) {
					ResponsePlan plan;
					plan.head.status = error;
					return plan;
				}
				return prepareUpload(sprt::move(path));
			}
			input = _upload->form;
		}
		if (request.bodyMode == BodyMode::Form) {
			input = JsonValue(JsonValue::Type::DICTIONARY);
			for (const auto &entry : request.form) { input.setString(entry.value, entry.name); }
		} else if (!request.body.empty()
				&& (_type == "application/cbor" || _type == data::MIME_SERENITY)) {
			input = data::read<memory::StandardInterface>(request.body);
		}
		step.input = data::write<memory::StandardInterface>(input, data::EncodeFormat::Cbor);
		auto ticket = Rc<DownloadTicket>::create(_store);
		step.execute = [ticket, scheme = _route.scheme, schemes = _route.schemes,
							   path = sprt::move(path), method = _method, query = _query,
							   filter = _route.filter, cbor, upload = _upload](
							   const db::Transaction &tx, const DatabaseRegistry &registry,
							   const Bytes &payload, const CancellationToken &) {
			if (upload) {
				upload->keepPublished.store(true);
			}
			return execute(tx, registry, scheme, schemes, path, method, query, filter, payload,
					cbor, upload.get(), ticket.get());
		};
		if (_upload) {
			step.resolved = [upload = _upload](bool committed, bool clean) {
				upload->keepPublished.store(committed || !clean);
			};
		}
		step.resume = [ticket, cbor, upload = _upload, store = _store,
							  redirect = redirectTarget(head, _method, _query)](
							  const Request &request, DbResult &&result) -> RequestAction {
			ResponsePlan plan;
			auto &bytes = result.bytes;
			if (upload && !upload->keepPublished.load()) {
				upload->discard();
			}
			if (bytes.size() < 2) {
				plan.head.status = 500;
				return plan;
			}
			plan.head.status = uint16_t(bytes[0]) << 8 | bytes[1];
			if (plan.head.status == 209) {
				return download(request, store, ticket.get(),
						BytesView(bytes.data() + 2, bytes.size() - 2));
			}
			if (result.committed && plan.head.status < 300 && !redirect.empty()) {
				plan.head.status = 303;
				plan.head.headers.emplace_back(HttpField{"Location", redirect});
				return plan;
			}
			if (plan.head.status == 204) {
				return plan;
			}
			plan.head.headers.emplace_back(
					HttpField{"Content-Type", cbor ? "application/cbor" : "application/json"});
			plan.head.headers.emplace_back(HttpField{"Vary", "Accept"});
			plan.head.contentLength = bytes.size() - 2;
			plan.compression = CompressionPolicy::Auto;
			plan.next = [bytes = sprt::move(bytes), offset = size_t(2)](size_t max,
								const CancellationToken &) mutable {
				BodyPart part;
				const auto count = sprt::min(max, bytes.size() - offset);
				part.bytes.assign(bytes.data() + offset, bytes.data() + offset + count);
				offset += count;
				part.eof = offset == bytes.size();
				return part;
			};
			return plan;
		};
		return step;
	}

private:
	static int responseFormat(const RequestHead &head) {
		int json = -1, cbor = -1, application = -1, wildcard = -1;
		bool present = false;
		for (const auto &entry : head.headers) {
			if (entry.name != "accept") {
				continue;
			}
			present = true;
			StringView list(entry.value);
			while (!list.empty()) {
				auto item = httpTrim(httpTake(list, ','));
				const auto media = httpLowercase(httpTrim(httpTake(item, ';')));
				int q = 1'000;
				while (!item.empty()) {
					auto param = httpTrim(httpTake(item, ';'));
					if (httpTrim(httpTake(param, '=')) == "q") {
						q = sprt::max(0, EncodingQuality::weight(param));
					}
				}
				if (media == "application/json") {
					json = sprt::max(json, q);
				} else if (media == "application/cbor") {
					cbor = sprt::max(cbor, q);
				} else if (media == "application/*") {
					application = sprt::max(application, q);
				} else if (media == "*/*") {
					wildcard = sprt::max(wildcard, q);
				}
			}
		}
		if (!present) {
			return 0;
		}
		int fallback = application < 0 ? wildcard : application;
		int jq = json < 0 ? fallback : json;
		int cq = cbor < 0 ? fallback : cbor;
		if (jq <= 0 && cq <= 0) {
			return -1;
		}
		return cq > jq || (cq == jq && cbor >= 0 && json < 0) ? 1 : 0;
	}

	static String redirectTarget(const RequestHead &head, StringView method,
			const JsonValue &query) {
		if (method == "GET" || method == "HEAD") {
			return {};
		}
		StringView target = query.getString("target");
		if (method == "DELETE" && query.isString("location")) {
			target = query.getString("location");
		}
		if (target.empty() || !httpFieldValue(target) || target.find('\\') != String::npos) {
			return {};
		}
		if (target.starts_with('/') && !target.starts_with("//")) {
			return String(target.data(), target.size());
		}
		auto prefix = mem_std::toString(head.secure ? "https://" : "http://", head.authority);
		if (target.starts_with(StringView(prefix)) && target.size() > prefix.size()
				&& target[prefix.size()] == '/') {
			return String(target.data(), target.size());
		}
		return {};
	}

	static bool containsInlineFile(const resource_impl::Resource &resource,
			const db::Value &value) {
		if (value.isArray()) {
			for (const auto &entry : value.asArray()) {
				if (containsInlineFile(resource, entry)) {
					return true;
				}
			}
		} else if (value.isDictionary()) {
			for (const auto &entry : value.asDict()) {
				auto field = resource.getUploadField(entry.first);
				if (field && field->isFile() && entry.second.isDictionary()
						&& entry.second.hasValue("content")) {
					return true;
				}
			}
		}
		return false;
	}

	static LogicResult execute(const db::Transaction &tx, const DatabaseRegistry &registry,
			StringView name, const Vector<ResourceScheme> &schemes, StringView path,
			StringView method, const JsonValue &query, const JsonValue &filter,
			const Bytes &payload, bool cbor, const UploadBatch *upload, DownloadTicket *ticket) {
		using resource_impl::Resource;
		ResourceErrors errors;
		auto scheme = registry.find(name);
		auto selection = filter.convert<memory::PoolInterface>();
		auto resource = scheme ? Resource::resolve(tx, *scheme, path, selection) : nullptr;
		uint16_t status = 404;
		db::Value value, envelope(db::Value::Type::DICTIONARY);
		if (!schemes.empty() && query.isDictionary() && (path.empty() || path == "/")) {
			db::Value deltas(db::Value::Type::DICTIONARY);
			for (const auto &entry : query.asDict()) {
				StringView requested(entry.first);
				auto alias = httpTake(requested, '/');
				for (const auto &scheme : schemes) {
					if (scheme.alias != alias) {
						continue;
					}
					auto resource = Resource::resolve(tx, *registry.find(scheme.scheme), requested);
					if (!resource || resource->getType() == resource_impl::ResourceType::File) {
						break;
					}
					resource->applyQuery(entry.second.convert<memory::PoolInterface>());
					if (query.getInteger("delta") > 0 && resource->isDeltaApplicable()
							&& !resource->getQueryDelta()) {
						resource->setQueryDelta(Time::microseconds(query.getInteger("delta")));
					}
					resource->prepare(db::QueryList::SimpleGet);
					if (resource->hasDelta()) {
						deltas.setInteger(resource->getSourceDelta().toMicroseconds(),
								StringView(entry.first));
					}
					value.setValue(resource->getResultObject(), StringView(entry.first));
					break;
				}
			}
			if (!value.empty()) {
				status = 200;
				envelope.setValue(sprt::move(deltas), "delta");
			}
		} else if (resource) {
			resource->setFilterData(selection);
			resource->applyQuery(query.convert<memory::PoolInterface>());
			if (method == "GET" || method == "HEAD") {
				resource->prepare(db::QueryList::SimpleGet);
				value = resource->getResultObject();
				if (resource->getType() == resource_impl::ResourceType::File) {
					if (auto file = describeFile(tx, value)) {
						if (query.getBool("stat")) {
							file.erase("key");
							file.setBool(true, "exists");
							value = sprt::move(file);
							status = 200;
						} else {
							ticket->pin(file.getString("key"));
							auto bytes = data::write<memory::StandardInterface>(
									file.convert<memory::StandardInterface>(),
									data::EncodeFormat::Cbor);
							bytes.insert(bytes.begin(), {0, 209});
							return {Status::Ok, sprt::move(bytes)};
						}
					}
				} else if (value
						&& !(resource->getType() == resource_impl::ResourceType::Object
								&& value.isArray() && value.empty())) {
					status = 200;
					writeCursor(envelope, resource->getQueries().getContinueToken());
				}
			} else {
				resource->prepare();
				if (method == "DELETE") {
					status = resource->removeObject() ? 204 : 403;
				} else {
					auto input = data::read<memory::PoolInterface>(payload);
					mem_pool::Vector<db::InputFile> files;
					if (upload) {
						files.reserve(upload->uploads.size());
						for (const auto &part : upload->uploads) {
							files.emplace_back(StringView(part.name).str<memory::PoolInterface>(),
									StringView(part.type).str<memory::PoolInterface>(),
									db::String(), db::String(), 0, int64_t(files.size()), true);
							files.back().path = StringView(part.key).str<memory::PoolInterface>();
							files.back().writeSize = part.size;
							files.back().managed = describeUpload(part);
						}
					}
					auto previous = s_resourceFiles;
					s_resourceFiles = &files;
					status = 400;
					if ((input.isDictionary() || input.isArray())
							&& !containsInlineFile(*resource, input)) {
						if (method == "POST" && resource->prepareCreate()) {
							value = resource->createObject(input, files);
							if (value) {
								status = 201;
							}
						} else if (method == "PUT" && resource->prepareUpdate()) {
							value = resource->updateObject(input, files);
							if (value) {
								status = 200;
							}
						} else if (method == "PATCH" && resource->prepareAppend()) {
							value = resource->appendObject(input);
							if (value) {
								status = 200;
							}
						}
					}
					s_resourceFiles = previous;
					for (const auto &file : files) {
						if (!file.registered) {
							status = 400;
						}
					}
				}
			}
			if (status != 204) {
				envelope.setInteger(resource->getSourceDelta().toMicroseconds(), "delta");
			}
			if (status >= 400 && resource->getStatus() != 200) {
				status = resource->getStatus();
			}
		}
		envelope.setBool(status < 400, "OK");
		envelope.setInteger(Time::now().toMicroseconds(), "date");
		if (status < 400) {
			envelope.setValue(sprt::move(value), "result");
		}
		if (status >= 400 || !errors.values.empty()) {
			envelope.setValue(sprt::move(errors.values), "errors");
		}
		auto format = cbor ? data::EncodeFormat::Cbor : data::EncodeFormat::Json;
		auto bytes = data::write<memory::StandardInterface>(
				envelope.convert<memory::StandardInterface>(), format);
		bytes.insert(bytes.begin(), {uint8_t(status >> 8), uint8_t(status)});
		return {status < 400 ? Status::Ok : Status::Declined, sprt::move(bytes)};
	}

	RequestAction prepareUpload(String path) {
		DbStep step;
		step.maxResultBytes = 64 * 1'024;
		step.execute = [scheme = _route.scheme, path = sprt::move(path), filter = _route.filter,
							   upload = _upload](const db::Transaction &tx,
							   const DatabaseRegistry &registry, const Bytes &,
							   const CancellationToken &) -> LogicResult {
			auto selection = filter.convert<memory::PoolInterface>();
			auto resource =
					resource_impl::Resource::resolve(tx, *registry.find(scheme), path, selection);
			if (!resource) {
				return {Status::Declined, {}};
			}
			db::Value fields(db::Value::Type::ARRAY);
			for (const auto &part : upload->uploads) {
				auto field = resource->getUploadField(part.name);
				if (!field || !field->isFile() || field->hasFlag(db::Flags::Protected)) {
					return {Status::Declined, {}};
				}
				db::Value options(db::Value::Type::DICTIONARY);
				const mem_pool::Vector<db::String> *types = nullptr;
				size_t limit = 0;
				if (field->getType() == db::Type::File) {
					auto slot = field->getSlot<db::FieldFile>();
					limit = slot->maxSize;
					types = &slot->allowedTypes;
				} else {
					auto slot = field->getSlot<db::FieldImage>();
					if (!slot->primary) {
						return {Status::Declined, {}};
					}
					limit = slot->maxSize;
					types = &slot->allowedTypes;
					options.setBool(true, "image");
					options.setInteger(slot->minImageSize.width, "minWidth");
					options.setInteger(slot->minImageSize.height, "minHeight");
					options.setInteger(slot->maxImageSize.width, "maxWidth");
					options.setInteger(slot->maxImageSize.height, "maxHeight");
					options.setBool(slot->minImageSize.policy == db::ImagePolicy::Reject,
							"rejectSmall");
					options.setBool(slot->maxImageSize.policy == db::ImagePolicy::Reject,
							"rejectLarge");
					db::Value thumbnails(db::Value::Type::ARRAY);
					for (const auto &thumb : slot->thumbnails) {
						db::Value entry(db::Value::Type::DICTIONARY);
						entry.setString(thumb.name, "name");
						entry.setInteger(thumb.width, "width");
						entry.setInteger(thumb.height, "height");
						thumbnails.addValue(sprt::move(entry));
					}
					options.setValue(sprt::move(thumbnails), "thumbnails");
				}
				if (part.size > limit) {
					return {Status::Declined, Bytes{1}};
				}
				options.setInteger(limit, "size");
				db::Value mime(db::Value::Type::ARRAY);
				for (const auto &type : *types) { mime.addString(type); }
				options.setValue(sprt::move(mime), "types");
				fields.addValue(sprt::move(options));
			}
			return {Status::Ok,
				data::write<memory::StandardInterface>(fields.convert<memory::StandardInterface>(),
						data::EncodeFormat::Cbor)};
		};
		step.resume = [self = Rc<ResourceHandler>(this)](const Request &request,
							  DbResult &&result) -> RequestAction {
			ResponsePlan plan;
			if (!result.committed) {
				plan.head.status = result.bytes.empty() ? 400 : 413;
				return plan;
			}
			const auto fields = data::read<memory::StandardInterface>(result.bytes);
			if (auto error = self->_upload->publish(fields, *request.context->getCancellation())) {
				plan.head.status = error;
				return plan;
			}
			self->_prepared = true;
			return self->handleRequestStep(request);
		};
		return step;
	}

	static db::Value describeUpload(const UploadPart &part) {
		auto describe = [](const PreparedBlob &blob) {
			db::Value value(db::Value::Type::DICTIONARY);
			value.setString(StringView(blob.key), "key");
			value.setString(StringView(blob.variant), "field");
			value.setString(StringView(blob.type), "type");
			value.setInteger(blob.size, "size");
			value.setInteger(blob.width, "width");
			value.setInteger(blob.height, "height");
			return value;
		};
		db::Value value(db::Value::Type::ARRAY);
		bool resized = false;
		for (const auto &variant : part.variants) {
			resized |= variant.variant.empty();
			value.addValue(describe(variant));
		}
		if (!resized) {
			value.addValue(describe(part));
		}
		return value;
	}

	static db::Value describeFile(const db::Transaction &tx, const db::Value &value) {
		if (!tx.getAdapter().getApplicationInterface()->usesManagedFiles()) {
			return {};
		}
		auto &file = value.isArray() ? value.getValue(0) : value;
		const auto id = file.getInteger("__oid");
		if (id <= 0) {
			return {};
		}
		db::Value result;
		auto &handle = *static_cast<DatabaseStore::Handle *>(tx.getAdapter().getBackendInterface());
		handle.performSimpleSelect(
				mem_pool::toString("SELECT key,size FROM __webserver_blobs_v1 WHERE file=", id),
				[&](db::sql::Result &rows) {
			for (auto row : rows) {
				result = file;
				result.setString(row.toString(0), "key");
				result.setInteger(row.toInteger(1), "size");
			}
		});
		return result;
	}

	static bool matchesTag(StringView list, StringView tag, bool weak) {
		while (!list.empty()) {
			auto item = httpTrim(httpTake(list, ','));
			if (weak && item.starts_with("W/")) {
				item = item.sub(2);
			}
			if (item == "*" || item == tag) {
				return true;
			}
		}
		return false;
	}

	static ResponsePlan download(const Request &request, const Rc<FileStore> &store,
			DownloadTicket *ticket, BytesView data) {
		ResponsePlan plan;
		const auto file = stappler::data::read<memory::StandardInterface>(data);
		const auto size = uint64_t(file.getInteger("size"));
		const auto &key = file.getString("key");
		auto fd = store ? FileStore::openBlob(store->root->fd, key, size) : nullptr;
		ticket->release();
		if (!fd) {
			plan.head.status = 500;
			return plan;
		}

		const auto tag = mem_std::toString('"', key, '"');
		const auto mtime = Time::microseconds(file.getInteger("mtime"));
		plan.head.headers.emplace_back(HttpField{"ETag", tag});
		plan.head.headers.emplace_back(HttpField{"Last-Modified", mtime.toHttp<String>()});
		plan.head.headers.emplace_back(HttpField{"Accept-Ranges", "bytes"});
		auto mtimeSeconds = mtime.toSeconds();
		const auto &head = request.getHead();
		StringView match, modified, range, ifRange;
		if (authHeader(head, "if-match", match) && !match.empty()) {
			if (!matchesTag(match, tag, false)) {
				plan.head.status = 412;
				return plan;
			}
		} else if (authHeader(head, "if-unmodified-since", modified)) {
			auto since = Time::fromHttp(modified).toSeconds();
			if (since && mtimeSeconds > since) {
				plan.head.status = 412;
				return plan;
			}
		}
		if (authHeader(head, "if-none-match", match) && !match.empty()) {
			if (matchesTag(match, tag, true)) {
				plan.head.status = 304;
				return plan;
			}
		} else if (authHeader(head, "if-modified-since", modified)) {
			auto since = Time::fromHttp(modified).toSeconds();
			if (since && mtimeSeconds <= since) {
				plan.head.status = 304;
				return plan;
			}
		}

		uint64_t begin = 0, length = size;
		if (head.method == "GET" && authHeader(head, "range", range) && range.starts_with("bytes=")
				&& range.find(',') == String::npos) {
			authHeader(head, "if-range", ifRange);
			if (ifRange.empty() || ifRange == tag
					|| (mtimeSeconds && Time::fromHttp(ifRange).toSeconds() == mtimeSeconds)) {
				auto spec = range.sub(6);
				auto dash = spec.find('-');
				if (dash != String::npos) {
					auto first = spec.sub(0, dash);
					auto last = spec.sub(dash + 1);
					uint64_t lo = 0, hi = 0;
					if ((!first.empty() || !last.empty())
							&& (first.empty() || httpUInt(first, 10, lo))
							&& (last.empty() || httpUInt(last, 10, hi))
							&& (first.empty() || last.empty() || lo <= hi)) {
						if (!size || (first.empty() ? hi == 0 : lo >= size)) {
							plan.head.status = 416;
							plan.head.headers.emplace_back(HttpField{"Content-Range",
								mem_std::toString("bytes */", size)});
							return plan;
						}
						if (first.empty()) {
							length = sprt::min(hi, size);
							begin = size - length;
						} else {
							begin = lo;
							length = last.empty() ? size - lo : sprt::min(hi, size - 1) - lo + 1;
						}
						plan.head.status = 206;
						plan.head.headers.emplace_back(HttpField{"Content-Range",
							mem_std::toString("bytes ", begin, '-', begin + length - 1, '/',
									size)});
					}
				}
			}
		}
		plan.head.contentLength = length;
		const auto &type = file.getString("type");
		plan.head.headers.emplace_back(HttpField{"Content-Type",
			type.empty() ? String("application/octet-stream") : type});
		plan.head.headers.emplace_back(HttpField{"Content-Disposition", "attachment"});
		plan.head.headers.emplace_back(HttpField{"X-Content-Type-Options", "nosniff"});
		plan.head.headers.emplace_back(HttpField{"X-FileSize", mem_std::toString(size)});
		plan.head.headers.emplace_back(
				HttpField{"X-FileModificationTime", mem_std::toString(mtime.toMicroseconds())});
		plan.next = [fd = sprt::move(fd), offset = begin, remaining = length](size_t credit,
							const CancellationToken &token) mutable {
			BodyPart part;
			if (token.isCancelled()) {
				part.status = Status::ErrorCancelled;
				return part;
			}
			auto size = size_t(sprt::min(uint64_t(credit), remaining));
			part.bytes.resize(size);
			size_t read = 0;
			while (read < size) {
				auto count = ::pread(fd->fd, part.bytes.data() + read, size - read, offset + read);
				if (count < 0 && errno == EINTR) {
					continue;
				}
				if (count <= 0) {
					part.status = Status::ErrorUnknown;
					return part;
				}
				read += size_t(count);
			}
			offset += size;
			remaining -= size;
			part.eof = remaining == 0;
			return part;
		};
		return plan;
	}

	static void writeCursor(db::Value &envelope, const db::ContinueToken &token) {
		if (!token.isInit()) {
			return;
		}
		db::Value cursor(db::Value::Type::DICTIONARY);
		cursor.setInteger(token.getStart(), "start");
		cursor.setInteger(token.getEnd(), "end");
		cursor.setInteger(token.getTotal(), "total");
		cursor.setInteger(token.getCount(), "count");
		cursor.setString(token.getField(), "field");
		if (token.hasNext()) {
			cursor.setString(token.encodeNext(), "next");
		}
		if (token.hasPrev()) {
			cursor.setString(token.encodePrev(), "prev");
		}
		envelope.setValue(sprt::move(cursor), "cursor");
	}

	ResourceRoute _route;
	JsonValue _query;
	String _type;
	StringView _method;
	Rc<FileStore> _store;
	Rc<UploadBatch> _upload;
	bool _prepared = false;
};
