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


db::Scheme *DatabaseRegistry::add(StringView name, db::Scheme::Options options, uint32_t version) {
	if (name.empty() || find(name)) {
		return nullptr;
	}
	for (auto c : name) {
		if (!httpAlpha(c) && !httpDigit(c) && c != '_') {
			return nullptr;
		}
	}
	auto pool = memory::pool::acquire();
	auto scheme = new (pool) db::Scheme(name, options, version);
	memory::pool::cleanup_register(pool, [scheme] { scheme->~Scheme(); });
	_schemes.emplace(scheme->getName(), scheme);
	return scheme;
}

const db::Scheme *DatabaseRegistry::find(StringView name) const {
	auto it = _schemes.find(name);
	return it == _schemes.end() ? nullptr : it->second;
}

namespace {
thread_local db::Value *s_resourceErrors = nullptr;
}

struct DatabaseStore final : Ref, db::ApplicationInterface {
	using Driver = db::sqlite::Driver;
	using Handle = db::sqlite::Handle;

	Rc<FileStore> fileStore;
	Rc<sprt::dispatch::Handle> fileCleanupTimer;
	Function<bool(Vector<String> &&)> fileSweep;

	bool usesManagedFiles() const override { return bool(fileStore) || s_resourceFiles != nullptr; }

	db::InputFile *getFileFromContext(int64_t id) const override {
		if (id >= 0 || !s_resourceFiles) { return nullptr; }
		const auto index = uint64_t(-(id + 1));
		return index < s_resourceFiles->size() ? &(*s_resourceFiles)[index] : nullptr;
	}

	db::Value createManagedFile(const db::Transaction &tx, const db::Field &field,
			const db::InputFile &file) const override {
		// Reject file handles outside the active resource call.
		auto active = getFileFromContext(file.negativeId());
		if (active != &file || active->registered || file.name != field.getName() || !field.isFile()
				|| (field.getType() == db::Type::File
						&& !db::File::validateFileField(this, field, file))) {
			return db::Value();
		}
		const bool image = field.getType() == db::Type::Image;
		db::Value fields(db::Value::Type::DICTIONARY);
		auto &handle = *static_cast<Handle *>(tx.getAdapter().getBackendInterface());
		for (const auto &blob : file.managed.asArray()) {
			const auto &key = blob.getString("key");
			const auto size = blob.getInteger("size");
			if (!FileStore::validKey(key) || size < 0) { return db::Value(); }
			db::Value meta(db::Value::Type::DICTIONARY);
			meta.setString(blob.getString("type"), "type");
			meta.setInteger(size, "size");
			if (blob.getInteger("width") > 0) {
				db::Value dimensions(db::Value::Type::DICTIONARY);
				dimensions.setInteger(blob.getInteger("width"), "width");
				dimensions.setInteger(blob.getInteger("height"), "height");
				meta.setValue(sprt::move(dimensions), "image");
			}
			auto record = db::Worker(*getFileScheme(), tx).create(meta, true);
			const auto id = record.getInteger("__oid");
			if (id <= 0 || !handle.performSimpleQuery(mem_pool::toString(
					"INSERT INTO __webserver_blobs_v1 (file,key,size) VALUES (", id, ",'", key,
					"',", size, ")"))) {
				handle.cancelTransaction();
				return db::Value();
			}
			auto &variant = blob.getString("field");
			if (!image) {
				active->registered = true;
				return db::Value(id);
			}
			fields.setInteger(id, variant.empty() ? field.getName() : StringView(variant));
		}
		active->registered = fields.hasValue(field.getName());
		return fields;
	}

	bool setupFileStore(Handle &handle) {
		if (!handle.performSimpleQuery(
				"CREATE TABLE IF NOT EXISTS __webserver_store_v1 (id INTEGER PRIMARY KEY CHECK(id=1),"
				" token TEXT NOT NULL);"
				"CREATE TABLE IF NOT EXISTS __webserver_blobs_v1 (file INTEGER PRIMARY KEY,"
				" key TEXT NOT NULL UNIQUE, size INTEGER NOT NULL);"
				"CREATE TABLE IF NOT EXISTS __webserver_garbage_v1 (key TEXT PRIMARY KEY);"
				"CREATE TRIGGER IF NOT EXISTS __webserver_blob_retire_v1 "
				"AFTER DELETE ON __webserver_blobs_v1 BEGIN "
				"INSERT OR IGNORE INTO __webserver_garbage_v1 VALUES (OLD.key); END;"
				"CREATE TRIGGER IF NOT EXISTS __webserver_blob_remove_v1 AFTER DELETE ON __files BEGIN "
				"DELETE FROM __webserver_blobs_v1 WHERE file=OLD.__oid; END;")) {
			return false;
		}
		return true;
	}

	bool recoverFileStore(Handle &handle) {
		String id;
		if (!handle.performSimpleSelect("SELECT token FROM __webserver_store_v1 WHERE id=1",
				[&](db::sql::Result &rows) {
			for (auto row : rows) {
				auto value = row.toString(0);
				id.assign(value.data(), value.size());
			}
		})) { return false; }
		if (id.empty()) {
			id = FileStore::generateKey();
			if (!FileStore::validKey(id) || !handle.performSimpleQuery(mem_pool::toString(
					"INSERT INTO __webserver_store_v1 VALUES (1,'", id, "')"))) {
				return false;
			}
		}
		auto final = fileStore->root->fd;
		auto staging = fileStore->stage->fd;
		if (!FileStore::validKey(id) || !fileStore->associate(final, id)
				|| !fileStore->associate(staging, id) || !retireFiles(handle)) { return false; }
		mem_pool::Set<mem_pool::String> present;
		bool valid = true;
		if (!handle.performSimpleSelect("SELECT key,size FROM __webserver_blobs_v1",
				[&](db::sql::Result &rows) {
			for (auto row : rows) {
				auto key = row.toString(0);
				const auto size = row.toInteger(1);
				if (size < 0 || !FileStore::openBlob(final, String(key.data(), key.size()), size)) {
					valid = false;
					return;
				}
				present.emplace(key.str<memory::PoolInterface>());
			}
		}) || !valid) { return false; }
		return FileStore::walk(staging, [&](const char *key) {
			return ::unlinkat(staging, key, 0) == 0;
		}) && FileStore::walk(final, [&](const char *key) {
			return present.find(StringView(key)) != present.end() || ::unlinkat(final, key, 0) == 0;
		}) && ::fsync(final) == 0 && ::fsync(staging) == 0
				&& handle.performSimpleQuery("DELETE FROM __webserver_garbage_v1");
	}

	void scheduleFileCleanup(const sprt::atomic<ServerState> *state) {
		if (!fileStore || state->load() == ServerState::Draining) { return; }
		fileCleanupTimer = Looper::getIfExists()->schedule(TimeInterval::seconds(1),
				[this, state](auto *, bool ok) {
			if (!ok) { return; }
			fileCleanupTimer = nullptr;
			if (state->load() == ServerState::Ready) { cleanFiles(); }
			scheduleFileCleanup(state);
		});
	}

	void cleanFiles() {
		if (!connection.get() || fileStore->sweepPending.exchange(true)) { return; }
		bool posted = false;
		auto work = memory::pool::create(pool);
		mem_pool::perform([&] {
			Handle handle(driver, connection);
			auto removed = fileStore->takeAcknowledged();
			for (const auto &item : removed) {
				if (!FileStore::validKey(item)) { continue; }
				handle.performSimpleQuery(mem_pool::toString(
						"DELETE FROM __webserver_garbage_v1 WHERE key='", item, "'"));
			}
			Vector<String> pending;
			if (retireFiles(handle) && handle.performSimpleSelect(
					"SELECT key FROM __webserver_garbage_v1 LIMIT 256", [&](db::sql::Result &rows) {
				for (auto row : rows) {
					auto key = row.toString(0);
					pending.emplace_back(key.data(), key.size());
				}
			}) && !pending.empty() && fileSweep) {
				posted = fileSweep(sprt::move(pending));
			}
		}, work);
		memory::pool::destroy(work);
		if (!posted) { fileStore->sweepPending.store(false); }
	}

	static bool retireFiles(Handle &handle) {
		return handle.performSimpleQuery(
				"DELETE FROM __files WHERE __oid IN "
				"(SELECT __oid FROM __removed WHERE __oid IN (SELECT file FROM __webserver_blobs_v1)"
				" ORDER BY __oid LIMIT 256);"
				"DELETE FROM __removed WHERE __oid IN "
				"(SELECT __oid FROM __removed ORDER BY __oid LIMIT 256) "
				"AND __oid NOT IN (SELECT __oid FROM __files);");
	}

	struct JobContext {
		DbPrincipal principal;
		Rc<RequestContext> request;
		StringView root;
		const SessionConfig *sessions = nullptr;
		AuthReply *authReply = nullptr;
		SessionMutation *mutation = nullptr;
		const db::Transaction *transaction = nullptr;
		bool internalAuth = false;
	};
	struct Deferred final : Ref {
		memory::pool_t *pool = nullptr;
		using CallbackType = db::Function<void(const db::Transaction &)>;
		CallbackType *callback = nullptr;
		JobContext context;
		bool init(memory::pool_t *parent) {
			pool = memory::pool::create(parent);
			return pool != nullptr;
		}
		~Deferred() {
			if (callback) {
				callback->~CallbackType();
			}
			if (pool) {
				memory::pool::destroy(pool);
			}
		}
	};

	memory::pool_t *pool = nullptr;
	const DatabaseConfig *config = nullptr;
	DatabaseRegistry *registry = nullptr;
	Driver *driver = nullptr;
	Driver::Handle connection = Driver::Handle(nullptr);
	const JobContext *current = nullptr;
	Vector<Rc<Deferred>> deferred;
	String lastDiagnostic;
	TimeInterval cleanupInterval;
	Rc<sprt::dispatch::Handle> cleanupTimer;

	void scheduleCleanup(const sprt::atomic<ServerState> *state) {
		if (!cleanupInterval.toMicros() || state->load() == ServerState::Draining) {
			return;
		}
		auto loop = Looper::getIfExists();
		cleanupTimer = loop->schedule(cleanupInterval, [this, state](auto *, bool ok) {
			if (!ok) {
				return;
			}
			cleanupTimer = nullptr;
			if (state->load() == ServerState::Ready) {
				purge();
			}
			scheduleCleanup(state);
		});
	}
	void purge() {
		if (!connection.get()) {
			return;
		}
		auto work = memory::pool::create(pool);
		mem_pool::perform([&] {
			Handle handle(driver, connection);
			const db::Value args[] = {db::Value(int64_t(sessionTime()))};
			handle.performBound("DELETE FROM __webserver_sessions_v1 WHERE rowid IN "
					"(SELECT rowid FROM __webserver_sessions_v1 WHERE expires<=? LIMIT 256)", args);
			const db::Value auditArgs[] = {db::Value(int64_t(
					(Time::now() - db::config::STORAGE_DEFAULT_INTERNAL_INTERVAL).toSeconds()))};
			handle.performBound("DELETE FROM __login WHERE id IN "
					"(SELECT id FROM __login WHERE date<? LIMIT 256)", auditArgs);
		}, work);
		memory::pool::destroy(work);
	}

	~DatabaseStore() {
		if (cleanupTimer) { cleanupTimer->cancel(); }
		if (fileCleanupTimer) { fileCleanupTimer->cancel(); }
		deferred.clear();
		if (connection.get()) {
			driver->finish(connection);
		}
		if (pool) {
			memory::pool::destroy(pool);
		}
	}

	db::Adapter getAdapterFromContext() const override {
		return current ? db::ApplicationInterface::getAdapterFromContext()
					   : db::Adapter(nullptr, nullptr);
	}
	StringView getDocumentRoot() const override { return current ? current->root : StringView(); }
	const db::Scheme *getUserScheme() const override { return registry->find("__users"); }
	const db::Scheme *getFileScheme() const override { return registry->find("__files"); }
	int64_t getUserIdFromContext() const override {
		return current ? current->principal.userId : 0;
	}
	void initTransaction(db::Transaction &tx) const override {
		tx.setRole(current ? current->principal.role : db::AccessRoleId::Nobody);
	}
	db::RequestData getRequestData() const override {
		if (!current || !current->request || !current->request->getHead()) {
			return {};
		}
		auto request = current->request;
		return {true, request->getClient()->getPeerAddress().host, request->getHead()->authority,
			request->getHead()->rawTarget};
	}
	void pushErrorMessage(db::Value &&value) const override {
		if (s_resourceErrors && s_resourceErrors->size() < 16) {
			const auto &message = value;
			const auto &source = message.getString("source");
			const auto &text = message.getString("text");
			if (source != "Database" && !text.empty() && text.size() <= 1024 && source.size() <= 64) {
				db::Value error(db::Value::Type::DICTIONARY);
				error.setString(source, "source");
				error.setString(text, "text");
				s_resourceErrors->addValue(sprt::move(error));
			}
		}
		if (!current) {
			auto &self = const_cast<DatabaseStore &>(*this);
			auto text = value.getString("text");
			self.lastDiagnostic.assign(text.data(), text.size());
		}
		db::ApplicationInterface::pushErrorMessage(sprt::move(value));
	}

	void scheduleAyncDbTask(
			const Callback<db::Function<void(const db::Transaction &)>(memory::pool_t *)> &setup)
			const override {
		auto &self = const_cast<DatabaseStore &>(*this);
		if (!current || self.deferred.size() >= 256) {
			error("Database", "Deferred DB queue is full");
			return;
		}
		auto task = Rc<Deferred>::create(pool);
		if (!task) {
			return;
		}
		task->context = *current;
		task->context.sessions = nullptr;
		task->context.authReply = nullptr;
		task->context.mutation = nullptr;
		task->context.transaction = nullptr;
		if (auto original = task->context.request; original && original->getHead()) {
			// Deferred callbacks may run after the network owner publishes a new snapshot.
			auto copy = Rc<RequestContext>::create(original->getClient(), original->getId(),
					original->getHost(), *original->getHead());
			copy->_authentication = original->_authentication;
			copy->_principal = original->_principal;
			copy->_session = original->_session;
			task->context.request = sprt::move(copy);
		}
		task->context.principal.role = db::AccessRoleId::System;
		mem_pool::perform([&] {
			task->callback = new (memory::pool::palloc(task->pool, sizeof(Deferred::CallbackType)))
					Deferred::CallbackType(setup(task->pool));
		}, task->pool);
		if (*task->callback) {
			self.deferred.emplace_back(sprt::move(task));
		}
	}
	bool open() {
		mem_pool::perform([&] {
			db::Map<StringView, StringView> params;
			params.emplace("dbname", config->path);
			params.emplace("journal", "wal");
			params.emplace("cache", "private");
			params.emplace("threading", "multi");
			connection = driver->connect(params);
			if (connection.get() && fileStore) {
				bool ok;
				{
					Handle handle(driver, connection);
					ok = handle.performSimpleQuery("PRAGMA synchronous=FULL");
				}
				if (!ok) {
					driver->finish(connection);
					connection = Driver::Handle(nullptr);
				}
			}
		}, pool);
		return connection.get() != nullptr;
	}
	bool bootstrap(const DatabaseConfig &cfg, const sprt::atomic<ServerState> &state,
			TimeInterval cleanup, const Rc<StagingBudget> &budget) {
		config = &cfg;
		if (cfg.storage) {
			fileStore = Rc<FileStore>::create(*cfg.storage, budget);
			if (!fileStore) {
				lastDiagnostic = "Unable to lock configured file directories";
				return false;
			}
		}
		cleanupInterval = cleanup;
		pool = memory::pool::create();
		bool ok = false;
		mem_pool::perform([&] {
			registry = new (pool) DatabaseRegistry;
			memory::pool::cleanup_register(pool, [this] { registry->~DatabaseRegistry(); });
			defineUserScheme(*registry->add("__users"));
			defineFileScheme(*registry->add("__files"));
			defineErrorScheme(*registry->add("__error"));
			if (cfg.registerSchemes && cfg.registerSchemes(*registry) != Status::Ok) {
				return;
			}
			driver = static_cast<Driver *>(db::sql::Driver::open(pool, this, "sqlite"));
			if (!driver || !open()) {
				return;
			}
			auto temporary = memory::pool::create(pool);
			mem_pool::perform([&] {
				Handle handle(driver, connection);
				handle.setProgressHandler(+[](void *arg) {
					return static_cast<const sprt::atomic<ServerState> *>(arg)->load()
									== ServerState::Draining
							? 1
							: 0;
				}, const_cast<sprt::atomic<ServerState> *>(&state));
				db::BackendInterface::Config dbConfig{cfg.id, getFileScheme()};
				ok = handle.initAdditive(dbConfig, registry->_schemes, [&](Handle &h) {
					return (!cleanupInterval.toMicros() || h.performSimpleQuery(SessionSchema))
							&& migrate(h, state);
				});
				handle.setProgressHandler(nullptr, nullptr);
				handle.recoverAutocommit();
				if (ok && fileStore) {
					ok = setupFileStore(handle) && recoverFileStore(handle);
					if (!ok) { lastDiagnostic = "File storage recovery failed"; }
				}
			}, temporary);
			memory::pool::destroy(temporary);
		}, pool);
		return ok;
	}

	bool migrate(Handle &handle, const sprt::atomic<ServerState> &state) {
		if (!handle.performSimpleQuery(
					"CREATE TABLE IF NOT EXISTS __webserver_migrations " "(id INTEGER PRIMARY " "KE" "Y " "CHECK(id = " "1), version " "INTEGER NOT NULL)")) {
			return false;
		}
		int64_t version = 0;
		if (!handle.performSimpleSelect("SELECT version FROM __webserver_migrations WHERE id=1",
					[&](db::sql::Result &rows) {
			for (auto row : rows) { version = row.toInteger(0); }
		}) || version < 0
				|| uint64_t(version) > config->migrations.size()) {
			return false;
		}
		for (size_t i = size_t(version); i < config->migrations.size(); ++i) {
			const auto &step = config->migrations[i];
			if (state.load() == ServerState::Draining || !handle.applyMigration(step.sql)
					|| !handle.performSimpleQuery(mem_pool::toString(
							"INSERT INTO __webserver_migrations VALUES(1,", step.version,
							") ON CONFLICT(id) DO UPDATE SET version=excluded.version"))) {
				return false;
			}
		}
		return state.load() != ServerState::Draining;
	}

	struct Control {
		const CancellationToken &token;
		uint64_t deadline;
		const sprt::atomic<bool> *forced = nullptr;
		Status status() const {
			if (token.isCancelled() || (forced && forced->load())) {
				return Status::ErrorCancelled;
			}
			return nowMicros() >= deadline ? Status::ErrorTimeout : Status::Ok;
		}
	};

	static bool readSession(const db::Transaction &, const SessionConfig &, bool secure,
			BytesView digest, AuthReply &);
	static bool authorize(const db::Transaction &, const SessionConfig &, const AuthInput &,
			AuthReply &);
	static bool mutate(const db::Transaction &, const RequestContext &, const SessionConfig &,
			const SessionMutation &, AuthReply &);

	DbResult execute(const JobContext &context, const Control &control, const DbStep &step,
			bool &infrastructure);
	void runDeferred(const Control &control);
};

DbResult DatabaseStore::execute(const JobContext &context, const Control &control,
		const DbStep &step, bool &infrastructure) {
	DbResult result;
	infrastructure = true;
	if (auto status = control.status(); status != Status::Ok) {
		result.status = status;
		return result;
	}
	if (!connection.get() && !open()) {
		result.status = Status::ErrorBusy;
		return result;
	}
	auto workPool = memory::pool::create(pool);
	bool clean = true;
	mem_pool::perform([&] {
		auto active = context;
		SessionMutation mutation;
		active.mutation = &mutation;
		current = &active;
		auto req = context.request;
		ScopedContext scope(req ? req->getHost() : nullptr, req ? req->getClient() : nullptr, req);
		driver->performWithStorage(connection, [&](const db::Adapter &adapter) {
			auto &handle = *static_cast<Handle *>(adapter.getBackendInterface());
			handle.setTransactionLevel(db::sqlite::TransactionLevel::Immediate);
			handle.setProgressHandler(+[](void *arg) {
				return static_cast<const Control *>(arg)->status() == Status::Ok ? 0 : 1;
			}, const_cast<Control *>(&control));

			auto transaction = db::Transaction::acquire(adapter);
			active.transaction = &transaction;
			result.committed = transaction.perform([&] {
				if (control.status() != Status::Ok) {
					return false;
				}
				if (req && active.sessions && active.authReply && !active.internalAuth
						&& req->_authentication != Authentication::Anonymous) {
					AuthReply latest;
					bool valid = false;
					if (req->_authentication == Authentication::Session) {
						if (!readSession(transaction, *active.sessions, req->getHead()->secure,
									BytesView(req->_sessionDigest), latest)) {
							return false;
						}
						valid = latest.authentication == Authentication::Session
								&& latest.principal.userId == req->_principal.userId;
					} else if (auto user = db::User::get(transaction,
									   uint64_t(req->_principal.userId))) {
						valid = sessionRole(*active.sessions, *user, latest.principal);
					}
					if (!valid || latest.principal.role != req->_principal.role) {
						active.authReply->error = valid
								? 403
								: (req->_authentication == Authentication::Session ? 409 : 401);
						result.status = Status::Declined;
						infrastructure = false;
						return false;
					}
				}
				auto output = step.execute(transaction, *registry, step.input, control.token);
				if (active.sessions && active.authReply && mutation.change
						&& output.status == Status::Ok) {
					if (mutation.status != Status::Ok) {
						active.authReply->error = 400;
					} else if (!mutate(transaction, *req, *active.sessions, mutation,
									   *active.authReply)) {
						return false;
					}
					if (active.authReply->error) {
						output.status = Status::Declined;
					}
				}
				if (output.bytes.size() > step.maxResultBytes) {
					result.status = Status::ErrorBufferOverflow;
					return false;
				}
				result.status = output.status;
				result.bytes = sprt::move(output.bytes);
				infrastructure = false;
				return result.status == Status::Ok && control.status() == Status::Ok;
			});
			transaction.release();
			handle.setProgressHandler(nullptr, nullptr);
			auto sqliteError = handle.getLastError() & 0xff;
			clean = handle.recoverAutocommit();
			driver->setUserId(connection, 0);
			if (!result.committed) {
				if (auto status = control.status(); status != Status::Ok) {
					result.status = status;
					infrastructure = true;
				} else if (sqliteError == SQLITE_BUSY || sqliteError == SQLITE_LOCKED) {
					result.status = Status::ErrorBusy;
					infrastructure = true;
				} else if (sqliteError || result.status == Status::Ok) {
					result.status = Status::ErrorUnknown;
					infrastructure = true;
				}
			}
		});
		current = nullptr;
	}, workPool);
	memory::pool::destroy(workPool);
	if (step.resolved) { step.resolved(result.committed, clean); }
	if (!clean) {
		driver->finish(connection);
		connection = Driver::Handle(nullptr);
		open();
	}
	return result;
}

void DatabaseStore::runDeferred(const Control &control) {
	// Committed background updates are independent of the HTTP client's lifetime.
	for (size_t n = 0; n < 256 && !deferred.empty(); ++n) {
		auto task = sprt::move(deferred.front());
		deferred.erase(deferred.begin());
		DbStep step;
		step.execute = [task](const db::Transaction &tx, const DatabaseRegistry &, const Bytes &,
							   const CancellationToken &) {
			(*task->callback)(tx);
			return LogicResult{};
		};
		bool infrastructure;
		if (!execute(task->context, control, step, infrastructure).committed) {
			error("Database", "Deferred DB update failed");
		}
	}
	if (!deferred.empty()) {
		deferred.clear();
		error("Database", "Deferred DB update limit reached");
	}
}

namespace {

db::sqlite::Handle &sessionHandle(const db::Transaction &tx) {
	return *static_cast<db::sqlite::Handle *>(tx.getAdapter().getBackendInterface());
}
db::Value sessionBlob(BytesView view) {
	return db::Value(db::Bytes(view.data(), view.data() + view.size()));
}
bool dropSession(const db::Transaction &tx, bool secure, BytesView digest) {
	auto context = ScopedContext::getCurrent();
	const db::Value args[] = {db::Value(context->getHost()->getId()), db::Value(int64_t(secure)),
		sessionBlob(digest)};
	return sessionHandle(tx).performBound(
			"DELETE FROM __webserver_sessions_v1 WHERE host=? AND secure=? AND digest=?", args);
}

} // namespace

bool DatabaseStore::readSession(const db::Transaction &tx, const SessionConfig &config, bool secure,
		BytesView digest, AuthReply &result) {
	auto context = ScopedContext::getCurrent();
	const db::Value args[] = {db::Value(context->getHost()->getId()), db::Value(int64_t(secure)),
		sessionBlob(digest), db::Value(int64_t(sessionTime()))};
	int64_t id = 0;
	auto ok = sessionHandle(tx).performBound(
			"SELECT user,version,expires,absolute,csrf,data FROM __webserver_sessions_v1 "
			"WHERE host=? AND secure=? AND digest=? AND expires>?4 AND absolute>?4", args,
			[&](db::sql::Result &rows) {
		for (auto row : rows) {
			auto csrf = row.toBytes(4);
			auto data = row.toBytes(5);
			if (csrf.size() != SessionTokenSize || data.size() > SessionDataLimit
					|| row.toInteger(1) <= 0) { return; }
			id = row.toInteger(0);
			result.snapshot.emplace(SessionSnapshot{uint64_t(row.toInteger(1)),
				uint64_t(row.toInteger(2)), uint64_t(row.toInteger(3)),
				data.empty() ? JsonValue() : stappler::data::read<memory::StandardInterface>(
						Bytes(data.data(), data.data() + data.size()))});
			result.csrf.assign(csrf.data(), csrf.data() + csrf.size());
		}
	});
	if (!ok) {
		return false;
	}
	auto user = id > 0 ? db::User::get(tx, uint64_t(id)) : nullptr;
	if (!user || !sessionRole(config, *user, result.principal)) {
		result.snapshot.reset();
		result.csrf.clear();
		return true;
	}
	result.authentication = Authentication::Session;
	result.digest.assign(digest.data(), digest.data() + digest.size());
	return true;
}

bool DatabaseStore::authorize(const db::Transaction &tx, const SessionConfig &config,
		const AuthInput &input, AuthReply &result) {
	auto request = ScopedContext::getCurrent()->getRequest();
	if (input.operation == AuthOperation::Load) {
		return readSession(tx, config, input.secure, BytesView(input.digest), result);
	}
	if (input.operation == AuthOperation::Touch || input.operation == AuthOperation::Logout) {
		if (input.operation == AuthOperation::Logout && !request->getSession()) {
			result.cookie = makeSessionCookie(input.secure, {}, 0);
			return true;
		}
		SessionMutation change;
		change.change = input.operation == AuthOperation::Touch ? SessionChange::Touch
																: SessionChange::Revoke;
		return mutate(tx, *request, config, change, result);
	}
	auto user = db::User::get(tx, input.name, input.password);
	if (!user || !sessionRole(config, *user, result.principal)) {
		result.error = 401;
		return true; // Commit the failed-login audit.
	}
	if (input.operation == AuthOperation::Basic) {
		result.authentication = Authentication::Basic;
		return true;
	}
	Bytes secret;
	if (!authRandom(secret) || !authRandom(result.csrf)) {
		return false;
	}
	result.digest = authDigest(BytesView(secret));
	auto token = authToken(BytesView(secret));
	OPENSSL_cleanse(secret.data(), secret.size());
	auto now = sessionTime();
	auto expires = sessionExpiry(now, config.idleTimeout);
	auto absolute = sessionExpiry(now, config.absoluteTimeout);
	if (!input.digest.empty() && !dropSession(tx, input.secure, BytesView(input.digest))) {
		return false;
	}
	const db::Value args[] = {db::Value(request->getHost()->getId()),
		db::Value(int64_t(input.secure)), sessionBlob(BytesView(result.digest)),
		db::Value(result.principal.userId), db::Value(int64_t(expires)),
		db::Value(int64_t(absolute)), sessionBlob(BytesView(result.csrf))};
	if (!sessionHandle(tx).performBound(
				"INSERT INTO __webserver_sessions_v1 " "VALUES(?,?,?, ?,1,?,?,?,X'')", args)) {
		return false;
	}
	result.authentication = Authentication::Session;
	result.snapshot.emplace(SessionSnapshot{1, expires, absolute, {}});
	result.cookie = makeSessionCookie(input.secure, token, expires);
	return true;
}

bool DatabaseStore::mutate(const db::Transaction &tx, const RequestContext &request,
		const SessionConfig &config, const SessionMutation &mutation, AuthReply &reply) {
	const auto secure = request.getHead()->secure;
	auto old = request.getSession();
	if (!old || request._sessionDigest.empty()) {
		reply.error = 409;
		return true;
	}
	if (*mutation.change == SessionChange::Revoke) {
		if (!dropSession(tx, secure, BytesView(request._sessionDigest))) {
			return false;
		}
		reply.cookie = makeSessionCookie(secure, {}, 0);
		reply.changed = true;
		return true;
	}
	const bool touch = *mutation.change == SessionChange::Touch;
	const auto now = sessionTime();
	auto expires = touch
			? sprt::min(old->absoluteExpiresAt,
					  sprt::max(old->expiresAt, sessionExpiry(now, config.idleTimeout)))
			: old->expiresAt;
	if (old->version >= INT64_MAX) {
		reply.error = 409;
		return true;
	}
	const db::Value args[] = {db::Value(request.getHost()->getId()), db::Value(int64_t(secure)),
		sessionBlob(BytesView(request._sessionDigest)), db::Value(int64_t(old->version)),
		db::Value(int64_t(now)), db::Value(int64_t(expires)), db::Value(int64_t(!touch)),
		db::Value(db::Bytes(mutation.data.begin(), mutation.data.end()))};
	bool updated = false;
	if (!sessionHandle(tx).performBound(
				"UPDATE __webserver_sessions_v1 SET version=version+1," " expires=?6,data=CASE " "W"
																								 "H"
																								 "E"
																								 "N"
																								 " "
																								 "?"
																								 "7"
																								 " "
																								 "T"
																								 "H"
																								 "E"
																								 "N"
																								 " "
																								 "?"
																								 "8"
																								 " "
																								 "E"
																								 "L"
																								 "S"
																								 "E"
																								 " "
																								 "d"
																								 "a"
																								 "t"
																								 "a"
																								 " " "END" " WHERE host=?1 AND " "secure=?2 AND " "digest=?3 AND " "version=?4 AND " "expires>?5 AND " "absolute>?5" " RETUR" "NING " "versio" "n",
				args, [&](db::sql::Result &rows) {
		for (auto row : rows) { updated = uint64_t(row.toInteger(0)) == old->version + 1; }
	})) {
		return false;
	}
	if (!updated) {
		reply.error = 409;
		return true;
	}
	reply.authentication = Authentication::Session;
	reply.principal = request._principal;
	reply.snapshot.emplace(*old);
	reply.snapshot->version++;
	reply.snapshot->expiresAt = expires;
	if (!touch) {
		reply.snapshot->data = data::read<memory::StandardInterface>(mutation.data);
	}
	reply.digest = request._sessionDigest;
	reply.csrf = request._csrf;
	reply.changed = true;
	reply.touched = touch;
	return true;
}

Status RequestContext::changeSession(const db::Transaction &tx, SessionChange change,
		JsonValue value) const {
	auto scope = ScopedContext::getCurrent();
	if (!scope || scope->getRequest() != this || !tx || !tx.isInTransaction()) {
		return Status::ErrorNotPermitted;
	}
	auto store = dynamic_cast<const DatabaseStore *>(tx.getAdapter().getApplicationInterface());
	auto job = store ? store->current : nullptr;
	if (!job || !job->transaction || job->transaction->getAdapter() != tx.getAdapter()
			|| !job->mutation || job->internalAuth || !job->sessions) {
		return Status::ErrorNotPermitted;
	}
	auto &mutation = *job->mutation;
	if (mutation.change || !_session) {
		mutation.change = change;
		return mutation.status = Status::ErrorInvalidArguemnt;
	}
	mutation.change = change;
	if (change == SessionChange::Save) {
		mutation.data = data::write<memory::StandardInterface>(value, data::EncodeFormat::Cbor);
		if (mutation.data.size() > SessionDataLimit) {
			return mutation.status = Status::ErrorBufferOverflow;
		}
	}
	return Status::Ok;
}
Status RequestContext::saveSession(const db::Transaction &tx, JsonValue value) const {
	return changeSession(tx, SessionChange::Save, sprt::move(value));
}
Status RequestContext::touchSession(const db::Transaction &tx) const {
	return changeSession(tx, SessionChange::Touch, {});
}
Status RequestContext::revokeSession(const db::Transaction &tx) const {
	return changeSession(tx, SessionChange::Revoke, {});
}
