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

#include <sprt/cxx/vector>
#include <sprt/cxx/string>
#include <stdio.h>
#include <string.h>
#include "../tests.h"

namespace sprt {

void performMallocVectorTests() {
	auto check = [](bool value, const char *name) {
		::printf("%s: %s\n", value ? "PASS" : test::failed("FAIL"), name);
	};
	__malloc_vector<unsigned char> source(2 * 1'024 * 1'024);
	for (size_t i = 0; i < source.size(); ++i) { source[i] = (i * 73 + i / 251) & 255; }
	const auto *first = source.data();
	__malloc_vector<unsigned char> bytes(first, first + source.size());
	check(bytes == source, "vector: large byte pointer construction");
	bytes.assign(first + 17, first + source.size() - 31);
	check(bytes.size() == source.size() - 48
			&& ::memcmp(bytes.data(), first + 17, bytes.size()) == 0,
			"vector: pointer assignment shrinks and preserves bytes");
	bytes.assign(first, first + source.size());
	check(bytes == source, "vector: pointer assignment grows and preserves bytes");
	bytes.assign(first, first + 2);
	auto inserted = bytes.insert(bytes.begin() + 1, first + 7, first + source.size());
	check(inserted == bytes.begin() + 1 && bytes.size() == source.size() - 5
			&& bytes.front() == first[0] && bytes.back() == first[1]
			&& ::memcmp(bytes.data() + 1, first + 7, source.size() - 7) == 0,
			"vector: pointer insertion reallocates and preserves both sides");
	bytes.reserve(source.size() * 2);
	inserted = bytes.insert(bytes.end(), first, first + 1'024);
	check(inserted == bytes.end() - 1'024
			&& ::memcmp(&*inserted, first, 1'024) == 0,
			"vector: pointer append into reserved storage");
	const unsigned char *empty = nullptr;
	bytes.assign(empty, empty);
	__malloc_vector<unsigned char> none(empty, empty);
	check(bytes.empty() && none.empty(), "vector: empty null pointer ranges");
	const int numbers[] = {257, 258, 259};
	bytes.assign(numbers, numbers + 3);
	check(bytes.size() == 3 && bytes[0] == 1 && bytes[1] == 2 && bytes[2] == 3,
			"vector: converting pointer ranges construct each element");
	__malloc_vector<int> ints(numbers, numbers + 3);
	ints.insert(ints.begin() + 1, numbers, numbers + 3);
	check(ints == __malloc_vector<int>{257, 257, 258, 259, 258, 259},
			"vector: bulk insertion counts elements rather than bytes");
	struct Base { int value; };
	struct Derived : Base { int extra; };
	const Derived derived[] = {{{7}, 70}, {{8}, 80}};
	__malloc_vector<Base> bases(derived, derived + 2);
	bases.insert(bases.end(), derived, derived + 2);
	check(bases.size() == 4 && bases[0].value == 7 && bases[1].value == 8
			&& bases[2].value == 7 && bases[3].value == 8,
			"vector: derived pointer ranges preserve the source stride");
	const __malloc_string strings[] = {"alpha", __malloc_string(128, 'b')};
	__malloc_vector<__malloc_string> names(strings, strings + 2);
	names.assign(strings + 1, strings + 2);
	names.insert(names.begin(), strings, strings + 2);
	check(names.size() == 3 && names[0] == strings[0]
			&& names[1] == strings[1] && names[2] == strings[1],
			"vector: nontrivial pointer ranges own their copies");
}

} // namespace sprt
