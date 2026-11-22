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

#ifndef XENOLITH_TOOLS_UIGEN_XLUICODEGEN_H_
#define XENOLITH_TOOLS_UIGEN_XLUICODEGEN_H_

#include "SPData.h"
#include "SPMemory.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::codegen {

using namespace mem_std;

constexpr size_t NoElement = maxOf<size_t>();

struct SourceSpan {
	String file;
	size_t offset = 0;
	size_t length = 0;
	size_t line = 1;
	size_t column = 1;
};

struct Diagnostic {
	String code;
	String message;
	SourceSpan source;
	String page;
	String element;
};

struct Element {
	String tag;
	String kind;
	String text;
	Map<String, String> attributes;
	Map<String, SourceSpan> attributeSources;
	SourceSpan source;
	size_t parent = NoElement;
	Vector<size_t> children;
};

struct StyleSource {
	String text;
	SourceSpan source;
	size_t element = NoElement;
};

struct Navigation {
	size_t element = NoElement;
	String operation;
	String target;
};

struct Page {
	String id;
	String source;
	String kind;
	String mount;
	String capture;
	String title;
	size_t root = NoElement;
	Vector<Element> elements;
	Vector<StyleSource> styles;
	Vector<Navigation> navigation;
};

struct Resource {
	String path;
	String kind;
};

struct Project {
	String unit;
	String nameSpace;
	String entry;
	String home;
	Vector<Page> pages;
	Vector<String> actions;
	Value widgets;
	Value fonts;
	Map<String, String> resources;
	Vector<Resource> assets;
	Vector<String> dependencies;
	Vector<String> unreachablePages;
};

enum class ReadStatus {
	Ok,
	Missing,
	OutsideRoot,
	Limit
};

class SP_PUBLIC SourceProvider {
public:
	virtual ~SourceProvider() = default;
	// Return a stable project-relative identity, rejecting symlinks outside the root.
	virtual ReadStatus read(StringView path, String &bytes, String &identity) = 0;
};

class SP_PUBLIC FileSourceProvider : public SourceProvider {
public:
	explicit FileSourceProvider(StringView projectRoot);
	ReadStatus read(StringView path, String &bytes, String &identity) override;

private:
	String _root;
};

struct ValidationResult {
	Project project;
	Vector<Diagnostic> diagnostics;
	bool ioFailure = false;
	bool valid() const { return diagnostics.empty(); }
};

SP_PUBLIC ValidationResult validate(SourceProvider &, StringView manifest = "project.json");
struct GenerationResult {
	Project project;
	Map<String, String> artifacts;
	Vector<Diagnostic> diagnostics;
	bool ioFailure = false;
	bool valid() const { return diagnostics.empty(); }
};

SP_PUBLIC GenerationResult generate(SourceProvider &, StringView manifest = "project.json");
SP_PUBLIC GenerationResult preview(SourceProvider &, StringView manifest = "project.json");
SP_PUBLIC Value writeDiagnostics(const ValidationResult &);
SP_PUBLIC int runTool(int argc, const char *argv[]);

} // namespace stappler::xenolith::ui::codegen

#endif // XENOLITH_TOOLS_UIGEN_XLUICODEGEN_H_
