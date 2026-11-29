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


namespace {

thread_local mem_pool::Vector<db::InputFile> *s_resourceFiles = nullptr;

class FileDescriptor final : public Ref {
public:
	bool init(int descriptor) {
		fd = descriptor;
		return fd >= 0;
	}
	~FileDescriptor() {
		if (fd >= 0) {
			::close(fd);
		}
	}
	int fd = -1;
};

struct StagingBudget final : Ref {
	sprt::atomic<size_t> bytes{0};
};

struct FileStore final : Ref {
	static constexpr size_t KeySize = 32;
	static constexpr size_t StagingQuota = 1'024 * 1'024 * 1'024;

	bool init(const StorageConfig &config, const Rc<StagingBudget> &sharedBudget) {
		budget = sharedBudget;
		maxFile = config.maxFileBytes;
		if (!validPath(config.root) || !validPath(config.stagingRoot) || !maxFile) {
			return false;
		}
		root = openDirectory(config.root);
		stage = openDirectory(config.stagingRoot);
		struct stat rootInfo{}, stageInfo{};
		if (!privateDirectory(root, rootInfo) || !privateDirectory(stage, stageInfo)
				|| rootInfo.st_dev != stageInfo.st_dev || rootInfo.st_ino == stageInfo.st_ino) {
			return false;
		}
		lock = Rc<FileDescriptor>::create(::openat(root->fd, ".webserver-lock",
				O_RDONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
		stageLock = Rc<FileDescriptor>::create(::openat(stage->fd, ".webserver-lock",
				O_RDONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
		return lock && stageLock && ::flock(lock->fd, LOCK_EX | LOCK_NB) == 0
				&& ::flock(stageLock->fd, LOCK_EX | LOCK_NB) == 0;
	}

	static bool validPath(const String &path) {
		return !path.empty() && path.front() == '/' && path.find('\0') == String::npos;
	}

	static Rc<FileDescriptor> openDirectory(StringView path) {
		auto current = Rc<FileDescriptor>::create(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
		++path;
		while (current && !path.empty()) {
			auto component = httpTake(path, '/');
			if (component.empty() || component == "." || component == "..") {
				return nullptr;
			}
			String name(component.data(), component.size());
			current = Rc<FileDescriptor>::create(::openat(current->fd, name.data(),
					O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
		}
		return current;
	}

	static bool privateDirectory(const Rc<FileDescriptor> &directory, struct stat &info) {
		return directory && ::fstat(directory->fd, &info) == 0 && S_ISDIR(info.st_mode)
				&& info.st_uid == ::geteuid() && (info.st_mode & 077) == 0;
	}

	static bool validKey(StringView key) {
		if (key.size() != KeySize) {
			return false;
		}
		for (const auto ch : key) {
			if ((ch < '0' || ch > '9') && (ch < 'a' || ch > 'f')) {
				return false;
			}
		}
		return true;
	}

	static String generateKey() {
		uint8_t bytes[KeySize / 2];
		if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
			return {};
		}
		constexpr char hex[] = "0123456789abcdef";
		String key;
		for (auto byte : bytes) {
			key.push_back(hex[byte >> 4]);
			key.push_back(hex[byte & 15]);
		}
		return key;
	}

	bool associate(int dir, StringView id) {
		auto marker = Rc<FileDescriptor>::create(
				::openat(dir, ".webserver-id", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
		if (marker) {
			char text[KeySize + 1];
			struct stat info{};
			return ::fstat(marker->fd, &info) == 0 && S_ISREG(info.st_mode)
					&& ::read(marker->fd, text, sizeof(text)) == KeySize
					&& StringView(text, KeySize) == id;
		}
		if (errno != ENOENT) {
			return false;
		}
		if (!walk(dir, [](const char *) { return false; })) {
			return false;
		}
		constexpr char temporary[] = ".webserver-id-pending";
		if (::unlinkat(dir, temporary, 0) != 0 && errno != ENOENT) {
			return false;
		}
		marker = Rc<FileDescriptor>::create(::openat(dir, temporary,
				O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
		if (!marker) {
			return false;
		}
		bool ok = ::write(marker->fd, id.data(), id.size()) == KeySize && ::fsync(marker->fd) == 0
				&& ::linkat(dir, temporary, dir, ".webserver-id", 0) == 0;
		return ::unlinkat(dir, temporary, 0) == 0 && ::fsync(dir) == 0 && ok;
	}

	template <typename Visitor>
	static bool walk(int dir, Visitor &&visitor) {
		auto fd = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (fd < 0) {
			return false;
		}
		auto scan = ::fdopendir(fd);
		if (!scan) {
			::close(fd);
			return false;
		}
		bool ok;
		for (;;) {
			errno = 0;
			auto entry = ::readdir(scan);
			if (!entry) {
				ok = errno == 0;
				break;
			}
			StringView name(entry->d_name);
			if (validKey(name) && !visitor(entry->d_name)) {
				ok = false;
				break;
			}
		}
		::closedir(scan);
		return ok;
	}

	static Rc<FileDescriptor> openBlob(int dir, const String &key, uint64_t size) {
		if (!validKey(key)) {
			return nullptr;
		}
		auto file = Rc<FileDescriptor>::create(
				::openat(dir, key.data(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
		struct stat info{};
		if (!file || ::fstat(file->fd, &info) != 0 || !S_ISREG(info.st_mode)
				|| size != uint64_t(info.st_size)) {
			return nullptr;
		}
		return file;
	}

	void pin(const String &key) {
		sprt::unique_lock lock(pinsMutex);
		++pins.try_emplace(key, 0).first->second;
	}

	void unpin(const String &key) {
		sprt::unique_lock lock(pinsMutex);
		auto it = pins.find(key);
		if (it != pins.end() && --it->second == 0) {
			pins.erase(it);
		}
	}

	void sweep(Vector<String> keys) {
		Vector<String> removed;
		for (auto &key : keys) {
			if (!validKey(key)) {
				continue;
			}
			bool pinned;
			{
				sprt::unique_lock lock(pinsMutex);
				pinned = pins.find(key) != pins.end();
			}
			if (!pinned && (::unlinkat(root->fd, key.data(), 0) == 0 || errno == ENOENT)) {
				removed.emplace_back(sprt::move(key));
			}
		}
		if (!removed.empty() && ::fsync(root->fd) == 0) {
			sprt::unique_lock lock(pinsMutex);
			acknowledged = sprt::move(removed);
		}
		sweepPending.store(false);
	}

	Vector<String> takeAcknowledged() {
		sprt::unique_lock lock(pinsMutex);
		return sprt::exchange(acknowledged, Vector<String>());
	}

	Rc<FileDescriptor> root, stage, lock, stageLock;
	sprt::atomic<bool> sweepPending = false;
	sprt::mutex pinsMutex;
	mem_std::Map<String, size_t> pins;
	Vector<String> acknowledged;
	size_t maxFile = 0;
	Rc<StagingBudget> budget;
	Function<bool(Function<void()> &&)> cleanupExecutor;
};

class DownloadTicket final : public Ref {
public:
	bool init(const Rc<FileStore> &value) {
		store = value;
		return bool(store);
	}

	void pin(StringView value) {
		key.assign(value.data(), value.size());
		store->pin(key);
	}

	void release() {
		if (!key.empty()) {
			store->unpin(key);
			key.clear();
		}
	}

	~DownloadTicket() { release(); }

private:
	Rc<FileStore> store;
	String key;
};

struct PreparedBlob {
	String key, type, variant;
	Rc<FileDescriptor> fd;
	uint64_t size = 0;
	uint32_t width = 0, height = 0;
	bool published = false;
};

struct UploadPart : PreparedBlob {
	String name;
	Vector<PreparedBlob> variants;
};

class UploadBatch final : public Ref {
public:
	bool init(Rc<FileStore> files, StringView boundary, StringView type, StringView name) {
		store = sprt::move(files);
		form = JsonValue(JsonValue::Type::DICTIONARY);
		if (boundary.empty()) {
			state = State::Raw;
			return part(name, type) == 0;
		}
		if (boundary.size() > 70) {
			return false;
		}
		for (auto ch : boundary) {
			if (ch < 32 || ch > 126) {
				return false;
			}
		}
		marker = mem_std::toString("--", boundary);
		separator = mem_std::toString("\r\n", marker);
		return true;
	}

	~UploadBatch() {
		Vector<String> staging, published;
		const bool removeFinal = !keepPublished.load();
		auto collect = [&](PreparedBlob &blob) {
			if (removeFinal && blob.published) {
				published.emplace_back(blob.key);
			}
			staging.emplace_back(sprt::move(blob.key));
		};
		for (auto &part : uploads) {
			collect(part);
			for (auto &variant : part.variants) { collect(variant); }
		}
		if (staging.empty()) {
			return;
		}
		Function<void()> cleanup = [store = store, charge = charged, staging = sprt::move(staging),
										   published = sprt::move(published)] {
			for (const auto &key : staging) { ::unlinkat(store->stage->fd, key.data(), 0); }
			for (const auto &key : published) { ::unlinkat(store->root->fd, key.data(), 0); }
			if (!published.empty()) {
				::fsync(store->root->fd);
			}
			store->budget->bytes.fetch_sub(charge);
		};
		if (!store->cleanupExecutor || !store->cleanupExecutor(Function<void()>(cleanup))) {
			cleanup();
		}
	}

	uint16_t feed(BytesView bytes, bool eof = false) {
		if (state == State::Raw) {
			StringView data;
			data.set(reinterpret_cast<const char *>(bytes.data()), bytes.size());
			return append(data);
		}
		if (state == State::End) {
			return 0;
		}
		if (!bytes.empty()) {
			buffer.append(reinterpret_cast<const char *>(bytes.data()), bytes.size());
		}
		for (;;) {
			StringView remaining;
			remaining.set(buffer.data(), buffer.size());
			if (state == State::Start) {
				if (buffer.size() < marker.size() + 2) {
					return 0;
				}
				if (!remaining.starts_with(StringView(marker))) {
					return 400;
				}
				buffer.erase(0, marker.size());
				if (!boundaryEnd()) {
					return 400;
				}
			} else if (state == State::Headers) {
				auto end = buffer.find("\r\n\r\n");
				if (end == String::npos) {
					return buffer.size() <= HeaderLimit ? 0 : 413;
				}
				if (end > HeaderLimit || ++parts > 256) {
					return 413;
				}
				if (auto code = headers(remaining.sub(0, end))) {
					return code;
				}
				buffer.erase(0, end + 4);
				state = State::Data;
			} else if (state == State::Data) {
				auto end = buffer.find(separator);
				if (end == String::npos || buffer.size() - end < separator.size() + 2) {
					auto keep = separator.size() + 1;
					auto count = end == String::npos
							? (buffer.size() > keep ? buffer.size() - keep : 0)
							: end;
					if (auto code = append(remaining.sub(0, count))) {
						return code;
					}
					buffer.erase(0, count);
					return 0;
				}
				auto suffix = remaining.sub(end + separator.size());
				const bool closing = suffix.starts_with("--");
				if (closing && suffix.size() < 4 && !eof) {
					if (auto code = append(remaining.sub(0, end))) {
						return code;
					}
					buffer.erase(0, end);
					return 0;
				}
				const bool finalDelimiter = closing
						&& (suffix.sub(2).starts_with("\r\n") || (eof && suffix.size() == 2));
				if (!finalDelimiter && !suffix.starts_with("\r\n")) {
					if (auto code = append(remaining.sub(0, end + 2))) {
						return code;
					}
					buffer.erase(0, end + 2);
					continue;
				}
				if (auto code = append(remaining.sub(0, end))) {
					return code;
				}
				if (!field.empty()) {
					if (form.hasValue(field)) {
						return 400;
					}
					form.setString(sprt::move(text), field);
					text.clear();
					field.clear();
				}
				buffer.erase(0, end + separator.size());
				boundaryEnd();
			} else {
				buffer.clear();
				return 0;
			}
		}
	}

	uint16_t finish() {
		if (state == State::Raw || state == State::End) {
			return 0;
		}
		if (auto error = feed(BytesView(), true)) {
			return error;
		}
		return state == State::End ? 0 : 400;
	}

	uint16_t publish(const JsonValue &fields, const CancellationToken &token) {
		if (state != State::End && state != State::Raw) {
			return 400;
		}
		if (token.isCancelled()) {
			return 503;
		}
		for (size_t i = 0; i < uploads.size(); ++i) {
			auto &part = uploads[i];
			const auto &field = fields.getValue(i);
			if (field.getBool("image")) {
				if (auto error = prepareImage(part, field)) {
					return error;
				}
			}
		}
		auto publishOne = [this, &token](PreparedBlob &part) {
			if (token.isCancelled() || ::fsync(part.fd->fd) != 0
					|| ::linkat(store->stage->fd, part.key.data(), store->root->fd, part.key.data(),
							   0)
							!= 0) {
				return false;
			}
			part.published = true;
			return true;
		};
		for (auto &part : uploads) {
			if (sprt::none_of(part.variants.begin(), part.variants.end(), [](const auto &variant) {
				return variant.variant.empty();
			}) && !publishOne(part)) {
				discard();
				return 507;
			}
			for (auto &variant : part.variants) {
				if (!publishOne(variant)) {
					discard();
					return 507;
				}
			}
		}
		if (!uploads.empty() && ::fsync(store->root->fd) != 0) {
			discard();
			return 507;
		}
		return 0;
	}

	void discard() {
		auto discardOne = [this](PreparedBlob &part) {
			if (part.published) {
				::unlinkat(store->root->fd, part.key.data(), 0);
				part.published = false;
			}
		};
		for (auto &part : uploads) {
			discardOne(part);
			for (auto &variant : part.variants) { discardOne(variant); }
		}
		::fsync(store->root->fd);
	}

	Rc<FileStore> store;
	Vector<UploadPart> uploads;
	JsonValue form;
	sprt::atomic<bool> keepPublished = false;

private:
	enum class State {
		Start,
		Headers,
		Data,
		End,
		Raw
	};
	static constexpr size_t HeaderLimit = 8 * 1'024;
	static constexpr size_t FieldLimit = 64 * 1'024;
	static constexpr size_t FieldsLimit = 1'024 * 1'024;
	State state = State::Start;
	String marker, separator, buffer, field, text;
	size_t charged = 0, formBytes = 0, parts = 0;

	bool boundaryEnd() {
		auto end = StringView(buffer).sub(0, 2);
		if (end != "--" && end != "\r\n") {
			return false;
		}
		state = end == "--" ? State::End : State::Headers;
		buffer.erase(0, 2);
		return true;
	}

	static bool parameter(StringView &list, StringView &key, StringView &value) {
		list = httpTrim(list);
		auto eq = list.find('=');
		if (eq == String::npos) {
			return false;
		}
		key = httpTrim(list.sub(0, eq));
		list = httpTrim(list.sub(eq + 1));
		if (list.starts_with('"')) {
			++list;
			auto end = list.find('"');
			if (end == String::npos) {
				return false;
			}
			value = list.sub(0, end);
			list = httpTrim(list.sub(end + 1));
			if (!list.empty() && !list.starts_with(';')) {
				return false;
			}
			if (!list.empty()) {
				++list;
			}
		} else {
			value = httpTrim(httpTake(list, ';'));
		}
		return !key.empty();
	}

	uint16_t headers(StringView lines) {
		StringView name, type;
		bool isFile = false, disposition = false;
		while (!lines.empty()) {
			auto line = httpTake(lines, '\n');
			if (line.ends_with('\r')) {
				line = line.sub(0, line.size() - 1);
			}
			auto key = httpLowercase(httpTake(line, ':'));
			line = httpTrim(line);
			if (key == "content-disposition") {
				if (disposition || httpLowercase(httpTrim(httpTake(line, ';'))) != "form-data") {
					return 400;
				}
				disposition = true;
				while (!line.empty()) {
					StringView param, value;
					if (!parameter(line, param, value)) {
						return 400;
					}
					if (param == "name") {
						name = value;
					}
					if (param == "filename") {
						isFile = true;
					}
				}
			} else if (key == "content-type") {
				if (!type.empty()) {
					return 400;
				}
				type = line;
			}
		}
		if (!disposition || name.empty() || name.size() > 256 || name.find('\0') != String::npos) {
			return 400;
		}
		if (isFile) {
			return part(name, type);
		}
		field.assign(name.data(), name.size());
		return 0;
	}

	uint16_t part(StringView name, StringView type) {
		if (uploads.size() == 16) {
			return 413;
		}
		if (!httpFieldValue(type)) {
			return 400;
		}
		type = httpTrim(httpTake(type, ';'));
		if (!type.empty()) {
			auto mime = type;
			if (!httpToken(httpTake(mime, '/')) || !httpToken(mime)) {
				return 400;
			}
		}
		for (auto &existing : uploads) {
			if (StringView(existing.name) == name) {
				return 400;
			}
		}
		auto key = FileStore::generateKey();
		if (key.empty()) {
			return 507;
		}
		auto fd = Rc<FileDescriptor>::create(::openat(store->stage->fd, key.data(),
				O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
		if (!fd) {
			return 507;
		}
		UploadPart upload;
		upload.name.assign(name.data(), name.size());
		upload.type = type.empty() ? String("application/octet-stream") : httpLowercase(type);
		upload.key = sprt::move(key);
		upload.fd = sprt::move(fd);
		uploads.emplace_back(sprt::move(upload));
		return 0;
	}

	uint16_t append(StringView bytes) {
		if (bytes.empty()) {
			return 0;
		}
		if (!field.empty()) {
			if (bytes.size() > FieldLimit - text.size() || bytes.size() > FieldsLimit - formBytes) {
				return 413;
			}
			text.append(bytes.data(), bytes.size());
			formBytes += bytes.size();
			return 0;
		}
		return writeBlob(uploads.back(), bytes);
	}

	uint16_t prepareImage(UploadPart &part, const JsonValue &field) {
		constexpr uint64_t pixelLimit = 16 * 1'024 * 1'024;
		Bytes input(size_t(part.size));
		size_t offset = 0;
		while (offset < input.size()) {
			auto count = ::pread(part.fd->fd, input.data() + offset, input.size() - offset, offset);
			if (count < 0 && errno == EINTR) {
				continue;
			}
			if (count <= 0) {
				return 507;
			}
			offset += size_t(count);
		}
		uint32_t width = 0, height = 0;
		CoderSource source(input);
		auto type = bitmap::getMimeType(bitmap::detectFormat(input.data(), input.size()).first);
		if (type.empty() || !bitmap::getImageSize(io::Producer(source), width, height) || !width
				|| !height || uint64_t(width) * height > pixelLimit) {
			return 400;
		}
		if (part.type != "application/octet-stream" && part.type != type) {
			return 400;
		}
		part.type.assign(type.data(), type.size());
		const auto &types = field.getArray("types");
		if (!types.empty() && sprt::find_if(types.begin(), types.end(), [type](const auto &entry) {
			return entry.getString() == type;
		}) == types.end()) {
			return 400;
		}
		part.width = width;
		part.height = height;

		auto ratio = [](uint32_t width, uint32_t height, size_t w, size_t h, bool up) {
			if (!w && !h) {
				return 1.0;
			}
			if (!w) {
				return double(h) / height;
			}
			if (!h) {
				return double(w) / width;
			}
			return up ? sprt::max(double(w) / width, double(h) / height)
					  : sprt::min(double(w) / width, double(h) / height);
		};
		const auto min = ratio(width, height, field.getInteger("minWidth"),
				field.getInteger("minHeight"), true);
		const auto max = ratio(width, height, field.getInteger("maxWidth"),
				field.getInteger("maxHeight"), false);
		if ((min > 1 && field.getBool("rejectSmall")) || (max < 1 && field.getBool("rejectLarge"))
				|| (min > 1 && max < min && max != 1)) {
			return 400;
		}
		const auto scale = min > 1 ? min : max < 1 ? max : 1.0;
		const auto &thumbnails = field.getArray("thumbnails");
		if (scale == 1.0 && thumbnails.empty()) {
			return 0;
		}
		mem_std::Bitmap bitmap(input.data(), input.size());
		if (!bitmap || bitmap.width() != width || bitmap.height() != height) {
			return 400;
		}
		auto variant = [&](StringView name, double scale) -> uint16_t {
			const double w = width * scale, h = height * scale;
			if (w > pixelLimit || h > pixelLimit || w * h > pixelLimit) {
				return 413;
			}
			auto output = bitmap.resample(sprt::max(uint32_t(w), 1U), sprt::max(uint32_t(h), 1U));
			if (!output) {
				return 400;
			}
			auto bytes = output.write(bitmap.getOriginalFormat());
			if (bytes.empty() || bytes.size() > uint64_t(field.getInteger("size"))) {
				return 413;
			}
			auto key = FileStore::generateKey();
			if (key.empty()) {
				return 507;
			}
			auto fd = Rc<FileDescriptor>::create(::openat(store->stage->fd, key.data(),
					O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
			if (!fd) {
				return 507;
			}
			auto &blob = part.variants.emplace_back();
			blob.key = sprt::move(key);
			blob.fd = sprt::move(fd);
			blob.variant.assign(name.data(), name.size());
			auto mime = bitmap::getMimeType(bitmap::detectFormat(bytes.data(), bytes.size()).first);
			blob.type.assign(mime.data(), mime.size());
			blob.width = output.width();
			blob.height = output.height();
			StringView data;
			data.set(reinterpret_cast<const char *>(bytes.data()), bytes.size());
			return writeBlob(blob, data);
		};
		if (scale != 1.0) {
			if (auto error = variant({}, scale)) {
				return error;
			}
		}
		for (const auto &entry : thumbnails) {
			auto scale = ratio(width, height, entry.getInteger("width"), entry.getInteger("height"),
					false);
			if (auto error = variant(entry.getString("name"), sprt::min(1.0, scale))) {
				return error;
			}
		}
		return 0;
	}

	uint16_t writeBlob(PreparedBlob &part, StringView bytes) {
		if (bytes.size() > store->maxFile - part.size) {
			return 413;
		}
		auto current = store->budget->bytes.load();
		do {
			if (bytes.size() > FileStore::StagingQuota - current) {
				return 507;
			}
		} while (!store->budget->bytes.compare_exchange_weak(current, current + bytes.size()));
		charged += bytes.size();
		while (!bytes.empty()) {
			const auto count = ::write(part.fd->fd, bytes.data(), bytes.size());
			if (count < 0 && errno == EINTR) {
				continue;
			}
			if (count <= 0) {
				return 507;
			}
			part.size += size_t(count);
			bytes += count;
		}
		return 0;
	}
};

} // namespace
