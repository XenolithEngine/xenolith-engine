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

#include <sprt/c/__sprt_fcntl.h>
#include <sprt/c/__sprt_unistd.h>
#include <sprt/c/sys/__sprt_file.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::codegen {

static bool ensureDirectory(StringView path) {
	filesystem::Stat stat;
	if (filesystem::stat(FileInfo(path), stat)) {
		return stat.type == FileType::Dir;
	}
	return filesystem::mkdir_recursive(FileInfo(path));
}

static bool writeArtifact(StringView path, const String &bytes) {
	auto directory = filepath::root(path);
	return (directory.empty() || ensureDirectory(directory))
			&& filesystem::write(FileInfo(path),
					BytesView(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
}

static String makeEscape(StringView value) {
	String result;
	for (auto c : value) {
		if (c == '$') {
			result += "$$";
		} else {
			if (c == ' ' || c == '#' || c == ':' || c == '\\') {
				result += '\\';
			}
			result += c;
		}
	}
	return result;
}

static bool safeOutput(StringView path, StringView unit, StringView depfile,
		bool previewOutput = false) {
	String clean;
	if (!pathJoin("", path, clean) || path != clean) {
		return false;
	}
	if (previewOutput && word(path, "index.html runtime.js demo-actions.js project.json")) {
		return true;
	}
	if (path == depfile && !depfile.empty()) {
		return true;
	}
	if (path.starts_with(StringView(toString(unit, ".assets/")))) {
		return true;
	}
	for (auto suffix :
			{".gen.h", ".gen.cpp", ".resources.json", ".sources.json", ".outputs.json"}) {
		if (path == toString(unit, suffix)) {
			return true;
		}
	}
	return false;
}

static bool regularOutputTree(StringView directory) {
	// Output links must not redirect replacement or rollback outside the selected directory.
	bool valid = true;
	filesystem::ftw(FileInfo(directory), [&](const FileInfo &info, FileType type) {
		if (type == FileType::Link) {
			valid = false;
		}
		return valid;
	}, -1, true);
	return valid;
}

struct OutputLock {
	int descriptor = -1;
	OutputLock(const String &path, bool acquire) {
		if (!acquire) {
			return;
		}
		descriptor = __sprt_open(path.c_str(),
				__SPRT_O_CREAT | __SPRT_O_RDWR | __SPRT_O_CLOEXEC | __SPRT_O_NOFOLLOW, 0600);
		if (descriptor >= 0 && __sprt_flock(descriptor, __SPRT_LOCK_EX | __SPRT_LOCK_NB) != 0) {
			__sprt_close(descriptor);
			descriptor = -1;
		}
	}
	~OutputLock() {
		if (descriptor >= 0) {
			__sprt_close(descriptor);
		}
	}
};

static int outputProject(GenerationResult &result, StringView directory, StringView depfile,
		bool check, bool previewOutput = false) {
	auto unit = previewOutput ? toString(result.project.unit, "-preview") : result.project.unit;
	auto output = [&](StringView name) { return toString(directory, '/', name); };
	if (!regularOutputTree(directory)) {
		return 74;
	}
	if (!check && !ensureDirectory(directory)) {
		return 74;
	}
	// The persistent inode keeps concurrent writers from recovering an active transaction.
	OutputLock directoryLock(toString(directory, "/.xluigen.lock"), !check);
	OutputLock lock(toString(directory, "/.", unit, ".lock"), !check);
	if (!check && (lock.descriptor < 0 || directoryLock.descriptor < 0)) {
		return 74;
	}
	auto manifestName = toString(unit, ".outputs.json");
	if (!depfile.empty()) {
		StringStream dep;
		dep << "$(XLUIGEN_OUT)/" << makeEscape(toString(unit, ".gen.cpp")) << " $(XLUIGEN_OUT)/"
			<< makeEscape(toString(unit, ".gen.h")) << " $(XLUIGEN_OUT)/" << makeEscape(depfile)
			<< ':';
		for (auto &path : result.project.dependencies) {
			dep << " $(XLUIGEN_SOURCE)/" << makeEscape(path);
		}
		dep << "\nXLUIGEN_REQUIRED_OUTPUTS :=";
		for (auto &artifact : result.artifacts) {
			dep << " $(XLUIGEN_OUT)/" << makeEscape(artifact.first);
		}
		dep << "\nifneq ($(words $(wildcard $(XLUIGEN_REQUIRED_OUTPUTS))),"
			<< result.artifacts.size() << ")\n.PHONY: xluigen-missing-owned-output\n"
			<< "$(XLUIGEN_OUT)/" << makeEscape(depfile)
			<< ": xluigen-missing-owned-output\nendif\n";
		result.artifacts.emplace(copy(depfile), dep.str());
		auto manifest =
				data::read<Interface>(StringView(result.artifacts.find(manifestName)->second));
		manifest.getValue("files").addString(copy(depfile));
		manifest.setString(copy(depfile), "depfile");
		result.artifacts.find(manifestName)->second = data::toString(manifest);
	}
	auto transaction = toString('.', unit, ".transaction");
	auto journalPath = output(toString(transaction, "/journal.json"));
	auto markerPath = output(toString(transaction, "/owner"));
	auto marker = toString("xluigen/1 ", unit);
	auto journal = data::readFile<Interface>(FileInfo(journalPath));
	const Value &savedJournal = journal;
	if (check && filesystem::exists(FileInfo(output(transaction)))) {
		return 2;
	}
	if (!check && filesystem::exists(FileInfo(output(transaction)))) {
		if (!filesystem::exists(FileInfo(journalPath))) {
			if (filesystem::readTextFile<Interface>(FileInfo(markerPath)) != marker) {
				if (!filesystem::remove(FileInfo(output(transaction)))) {
					return 74;
				}
			} else if (!filesystem::remove(FileInfo(output(transaction)), true)) {
				return 74;
			}
		} else {
			if (filesystem::readTextFile<Interface>(FileInfo(markerPath)) != marker
					|| !journal.isDictionary() || savedJournal.getString("unit") != unit) {
				return 74;
			}
			if (!savedJournal.getBool("complete")) {
				for (auto &entry : savedJournal.getArray("entries")) {
					auto path = entry.getString("path");
					if (!safeOutput(path, unit, savedJournal.getString("depfile"), previewOutput)
							&& !safeOutput(path, unit, savedJournal.getString("oldDepfile"),
									previewOutput)) {
						return 74;
					}
					auto backup = output(toString(transaction, "/old/", path));
					if (entry.getBool("existed")) {
						if (!filesystem::exists(FileInfo(backup))
								|| !writeArtifact(output(path),
										filesystem::readTextFile<Interface>(FileInfo(backup)))) {
							return 74;
						}
					} else {
						filesystem::remove(FileInfo(output(path)));
					}
				}
			}
			if (!filesystem::remove(FileInfo(output(transaction)), true)) {
				return 74;
			}
		}
	}
	bool ownershipConflict = false;
	filesystem::ftw(FileInfo(directory), [&](const FileInfo &info, FileType type) {
		auto name = filepath::lastComponent(info.path);
		if (type == FileType::File && name.ends_with(".outputs.json") && name != manifestName) {
			const auto owner = data::readFile<Interface>(info);
			for (auto &file : owner.getArray("files")) {
				if (file.isString() && result.artifacts.count(file.getString())) {
					ownershipConflict = true;
				}
			}
		}
		return !ownershipConflict;
	}, 1);
	if (ownershipConflict) {
		return 74;
	}
	const auto previous = data::readFile<Interface>(FileInfo(output(manifestName)));
	if (previewOutput && !filesystem::exists(FileInfo(output(manifestName)))) {
		for (auto &artifact : result.artifacts) {
			if (filesystem::exists(FileInfo(output(artifact.first)))) {
				return 74;
			}
		}
	}
	auto oldDep = previous.getString("depfile");
	Vector<String> oldFiles;
	for (auto &file : previous.getArray("files")) {
		if (!file.isString() || !safeOutput(file.getString(), unit, oldDep, previewOutput)) {
			return 74;
		}
		oldFiles.emplace_back(file.getString());
	}
	bool fresh = filesystem::exists(FileInfo(output(toString(unit, ".assets"))));
	for (auto &artifact : result.artifacts) {
		if (!filesystem::exists(FileInfo(output(artifact.first)))
				|| filesystem::readTextFile<Interface>(FileInfo(output(artifact.first)))
						!= artifact.second) {
			fresh = false;
		}
	}
	for (auto &old : oldFiles) {
		if (!result.artifacts.count(old)) {
			fresh = false;
		}
	}
	if (check) {
		return fresh ? 0 : 2;
	}
	if (fresh) {
		return 0;
	}
	if (!ensureDirectory(directory) || !ensureDirectory(output(toString(unit, ".assets")))
			|| !filesystem::mkdir(FileInfo(output(transaction)))) {
		return 74;
	}
	if (!writeArtifact(markerPath, marker)) {
		filesystem::remove(FileInfo(output(transaction)), true);
		return 74;
	}
	Map<String, bool> all;
	for (auto &old : oldFiles) { all.emplace(old, true); }
	for (auto &artifact : result.artifacts) { all.emplace(artifact.first, true); }
	journal = Value();
	journal.setString(unit, "unit");
	journal.setString(copy(depfile), "depfile");
	journal.setString(oldDep, "oldDepfile");
	auto &entries = journal.emplace("entries");
	entries = Value(Value::Type::ARRAY);
	for (auto &file : all) {
		filesystem::Stat stat;
		if (filesystem::stat(FileInfo(output(file.first)), stat) && stat.type != FileType::File) {
			filesystem::remove(FileInfo(output(transaction)), true);
			return 74;
		}
		auto path = output(file.first);
		bool existed = filesystem::exists(FileInfo(path));
		if (existed) {
			auto bytes = filesystem::readTextFile<Interface>(FileInfo(path));
			if (!writeArtifact(output(toString(transaction, "/old/", file.first)), bytes)) {
				filesystem::remove(FileInfo(output(transaction)), true);
				return 74;
			}
		}
		Value entry;
		entry.setString(file.first, "path");
		entry.setBool(existed, "existed");
		entries.addValue(move(entry));
	}
	for (auto &artifact : result.artifacts) {
		if (!writeArtifact(output(toString(transaction, "/new/", artifact.first)),
					artifact.second)) {
			filesystem::remove(FileInfo(output(transaction)), true);
			return 74;
		}
	}
	if (!writeArtifact(toString(journalPath, ".tmp"), data::toString(journal))
			|| !filesystem::move(FileInfo(toString(journalPath, ".tmp")), FileInfo(journalPath))) {
		filesystem::remove(FileInfo(output(transaction)), true);
		return 74;
	}
	bool success = true;
	auto replace = [&](const String &name, const String &bytes) {
		auto path = output(name);
		if (filesystem::exists(FileInfo(path))
				&& filesystem::readTextFile<Interface>(FileInfo(path)) == bytes) {
			return true;
		}
		auto staged = output(toString(transaction, "/new/", name));
		return ensureDirectory(filepath::root(path))
				&& filesystem::move(FileInfo(staged), FileInfo(path));
	};
	for (auto &artifact : result.artifacts) {
		if (artifact.first != manifestName && !replace(artifact.first, artifact.second)) {
			success = false;
			break;
		}
	}
	if (success) {
		for (auto &old : oldFiles) {
			if (!result.artifacts.count(old) && filesystem::exists(FileInfo(output(old)))
					&& !filesystem::remove(FileInfo(output(old)))) {
				success = false;
				break;
			}
		}
	}
	if (success) {
		success = replace(manifestName, result.artifacts.find(manifestName)->second);
	}
	if (!success) {
		bool restored = true;
		for (auto &entry : entries.getArray()) {
			auto path = entry.getString("path");
			if (entry.getBool("existed")) {
				restored = writeArtifact(output(path),
								   filesystem::readTextFile<Interface>(
										   FileInfo(output(toString(transaction, "/old/", path)))))
						&& restored;
			} else {
				filesystem::remove(FileInfo(output(path)));
			}
		}
		if (restored) {
			filesystem::remove(FileInfo(output(transaction)), true);
		}
		return 74;
	}
	journal.setBool(true, "complete");
	if (!writeArtifact(toString(journalPath, ".tmp"), data::toString(journal))
			|| !filesystem::move(FileInfo(toString(journalPath, ".tmp")), FileInfo(journalPath))) {
		return 74;
	}
	return filesystem::remove(FileInfo(output(transaction)), true) ? 0 : 74;
}

int runTool(int argc, const char *argv[]) {
	bool json = false;
	String path, out, depfile;
	if (argc < 3 || !word(argv[1], "validate generate check preview")) {
		sprt::cerr << "Usage: xluigen validate|generate|check|preview PROJECT [--out DIR] "
					  "[--depfile FILE] " "[--diagnostics text|json]\n";
		return 64;
	}
	StringView command(argv[1]);
	path = argv[2];
	Map<String, bool> seen;
	for (int i = 3; i < argc; ++i) {
		StringView option(argv[i]);
		if (!word(option, "--diagnostics --out --depfile")
				|| !seen.emplace(copy(option), true).second || ++i == argc) {
			return 64;
		}
		if (option == "--diagnostics") {
			if (!word(argv[i], "text json")) {
				return 64;
			}
			json = StringView(argv[i]) == "json";
		} else if (option == "--out") {
			out = argv[i];
		} else {
			depfile = argv[i];
		}
	}
	if ((command == "validate" && (!out.empty() || !depfile.empty()))
			|| (command != "validate" && out.empty())) {
		return 64;
	}
	if (command == "preview" && !depfile.empty()) {
		return 64;
	}
	if (!depfile.empty()) {
		String clean;
		if (!pathJoin("", depfile, clean) || clean != depfile || depfile.front() == '.'
				|| depfile.find('/') != maxOf<size_t>() || !StringView(depfile).ends_with(".d")) {
			return 64;
		}
	}
	auto slash = StringView(path).rfind('/');
	String root = slash == maxOf<size_t>() ? String(".")
			: slash == 0				   ? String("/")
										   : copy(StringView(path).sub(0, slash));
	String name = slash == maxOf<size_t>() ? path : copy(StringView(path).sub(slash + 1));
	FileSourceProvider provider(root);
	auto generated = command == "validate" ? GenerationResult()
			: command == "preview"		   ? preview(provider, name)
										   : generate(provider, name);
	ValidationResult result;
	if (command == "validate") {
		result = validate(provider, name);
	} else {
		result.diagnostics = move(generated.diagnostics);
		result.ioFailure = generated.ioFailure;
	}
	int status = 0;
	if (result.valid() && command != "validate") {
		auto absolute = filesystem::currentDir<Interface>(out);
		status = outputProject(generated, absolute, depfile, command == "check",
				command == "preview");
		if (status == 74) {
			result.ioFailure = true;
			result.diagnostics.emplace_back(
					Diagnostic{"UIGEN_IO", "Cannot publish or recover generated output",
						SourceSpan{toString(generated.project.unit, ".outputs.json")}});
		}
	}
	if (json) {
		sprt::cerr << data::toString(writeDiagnostics(result)) << '\n';
	} else {
		for (auto &d : result.diagnostics) {
			sprt::cerr << d.source.file << ':' << d.source.line << ':' << d.source.column << ": "
					   << d.code << ": " << d.message << '\n';
		}
	}
	if (!result.valid()) {
		return result.ioFailure ? 74 : 1;
	}
	if (command == "validate") {
		sprt::cout << "Validated " << result.project.pages.size() << " pages, "
				   << result.project.dependencies.size() << " dependencies\n";
	} else if (status == 0) {
		sprt::cout << (command == "check" ? "Up to date: " : "Generated: ")
				   << generated.project.unit << '\n';
	} else if (!json) {
		sprt::cerr << "Generated output is stale\n";
	}
	return status;
}

} // namespace stappler::xenolith::ui::codegen
