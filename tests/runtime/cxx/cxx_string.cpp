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

#include <sprt/runtime/stringview.h>
#include <sprt/runtime/stream.h>
#include <sprt/cxx/algorithm>
#include <sprt/cxx/string>
#include <sprt/cxx/cstring>
#include <sprt/cxx/cctype>
#include <sprt/runtime/string.h>

namespace sprt {

static void runTest(const callback<void(StringView)> &stream, StringView name, size_t &count,
		size_t &passed, const callback<bool()> &testCb) {
	++count;
	stream << "- " << name << ": ";
	auto success = testCb();
	if (success) {
		++passed;
		stream << " ok\n";
	} else {
		stream << " failed\n";
	}
}

template <typename String>
void performStringTests() {
	auto &stream = sprt::cout;

	size_t count = 0;
	size_t passed = 0;

	static_assert(_itoa::_itoa_len(int64_t(-9'223'372'036'854'775'807LL - 1)) == 20);
	static_assert(_itoa::_itoa_len(int32_t(-2'147'483'647 - 1)) == 11);
	static_assert(_itoa::_itoa_hex_len(int64_t(-9'223'372'036'854'775'807LL - 1)) == 17);
	runTest(stream, "itoa minimum signed value in every character width", count, passed, [&] {
		auto test = []<typename Char>() {
			Char buffer[INT_MAX_DIGITS];
			volatile int64_t minimum = -9'223'372'036'854'775'807LL - 1;
			auto size = itoa(minimum, buffer, INT_MAX_DIGITS);
			constexpr const char *expected = "-9223372036854775808";
			if (size != 20 || itoa<Char>(minimum, nullptr, 0) != size) {
				return false;
			}
			for (size_t i = 0; i < size; ++i) {
				if (buffer[INT_MAX_DIGITS - size + i] != Char(expected[i])) {
					return false;
				}
			}
			return true;
		};
		return test.template operator()<char>() && test.template operator()<char16_t>()
				&& test.template operator()<char32_t>();
	});

	runTest(stream, "Default ctor test", count, passed, [&] {
		String s("Встроенный экран");

		auto s2 = s;
		return s2 == s;
	});

	runTest(stream, "Default ctor test", count, passed, [&] {
		String s;
		return s.empty() && (s.length() == 0) && (s.size() == 0);
	});

	runTest(stream, "Fill ctor test", count, passed, [&] {
		String s(4, '=');
		stream << s.data();
		return s.size() == 4 && strcmp(s.data(), "====") == 0;
	});

	runTest(stream, "Substring ctor test", count, passed, [&] {
		const String other("Exemplary");
		String s(other, 1, other.length() - 2);
		stream << s.data();
		return s.size() == "xemplar"_len && strcmp(s.data(), "xemplar") == 0;
	});

	runTest(stream, "C-style ctor test", count, passed, [&] {
		String s("C-style string", 7);
		stream << s.data();
		return s.size() == "C-style"_len && strcmp(s.data(), "C-style") == 0;
	});

	runTest(stream, "C-style ctor-with-zero test", count, passed, [&] {
		String s("C-style\0string");
		stream << s.data();
		return s.size() == "C-style"_len && strcmp(s.data(), "C-style") == 0;
	});

	runTest(stream, "Input iterator ctor test", count, passed, [&] {
		char mutable_c_str[] = "another C-style string";
		String s(sprt::begin(mutable_c_str) + 8, sprt::end(mutable_c_str) - 1);
		stream << s.data();
		return s.size() == "C-style string"_len && strcmp(s.data(), "C-style string") == 0;
	});

	runTest(stream, "Copy ctor test", count, passed, [&] {
		const String other("Exemplar");
		String s(other);
		stream << s.data();
		return s.size() == "Exemplar"_len && strcmp(s.data(), "Exemplar") == 0;
	});

	runTest(stream, "Move ctor test", count, passed, [&] {
		String s(String("C++ by ") + String("example"));
		stream << s.data();
		return s.size() == "C++ by example"_len && strcmp(s.data(), "C++ by example") == 0;
	});

	runTest(stream, "Init list ctor test", count, passed, [&] {
		String s({'C', '-', 's', 't', 'y', 'l', 'e'});
		stream << s.data();
		return s.size() == "C-style"_len && strcmp(s.data(), "C-style") == 0;
	});

	runTest(stream, "Init list ctor test", count, passed, [&] {
		String s(3, sprt::toupper_c('a'));
		stream << s.data();
		return s.size() == "AAA"_len && strcmp(s.data(), "AAA") == 0;
	});

	String s;
	runTest(stream, "Fill assign test", count, passed, [&] {
		s.assign(4, '=');
		stream << s.data();
		return s.size() == 4 && strcmp(s.data(), "====") == 0;
	});

	runTest(stream, "Copy assign test", count, passed, [&] {
		const String c("Exemplary");
		s.assign(c);
		stream << s.data();
		return s.size() == "Exemplary"_len && strcmp(s.data(), "Exemplary") == 0;
	});

	runTest(stream, "Substring assign test", count, passed, [&] {
		const String c("Exemplary");
		s.assign(c, 1, c.length() - 2);
		stream << s.data();
		return s.size() == "xemplar"_len && strcmp(s.data(), "xemplar") == 0;
	});

	runTest(stream, "Move assign test", count, passed, [&] {
		s.assign(String("C++ by ") + "example");
		stream << s.data();
		return s.size() == "C++ by example"_len && strcmp(s.data(), "C++ by example") == 0;
	});

	runTest(stream, "C-style assign test", count, passed, [&] {
		s.assign("C-style string", 7);
		stream << s.data();
		return s.size() == "C-style"_len && strcmp(s.data(), "C-style") == 0;
	});

	runTest(stream, "C-style-zero assign test", count, passed, [&] {
		s.assign("C-style\0string");
		stream << s.data();
		return s.size() == "C-style"_len && strcmp(s.data(), "C-style") == 0;
	});

	runTest(stream, "InputIter assign test", count, passed, [&] {
		s.assign({'C', '-', 's', 't', 'y', 'l', 'e'});
		stream << s.data();
		return s.size() == "C-style"_len && strcmp(s.data(), "C-style") == 0;
	});

	runTest(stream, "back() test", count, passed, [&] {
		String s("Exemplary");
		char &back = s.back();
		back = 's';
		stream << s.data();
		return s.size() == "Exemplars"_len && strcmp(s.data(), "Exemplars") == 0;
	});

	runTest(stream, "const back() test", count, passed, [&] {
		const String s("Exemplary");
		char const &back = s.back();
		stream << back;
		return back == 'y';
	});

	runTest(stream, "front() test", count, passed, [&] {
		String s("Exemplary");
		char &fr = s.front();
		fr = 'e';
		stream << s.data();
		return s.size() == "exemplary"_len && strcmp(s.data(), "exemplary") == 0;
	});

	runTest(stream, "const front() test", count, passed, [&] {
		const String s("Exemplary");
		char const &fr = s.front();
		stream << fr;
		return fr == 'E';
	});

	runTest(stream, "data() test", count, passed, [&] {
		const String s("Emplary");

		bool l = s.size() == sprt::strlen(s.data());
		bool eq1 = sprt::equal(s.begin(), s.end(), s.data());
		bool eq2 = sprt::equal(s.data(), s.data() + s.size(), s.begin());
		bool nterm = 0 == *(s.data() + s.size());

		stream << "length: " << l << ", "
			   << "eq1: " << eq1 << ", "
			   << "eq2: " << eq2 << ", "
			   << "nterm: " << nterm;

		return l && eq1 && eq2 && nterm;
	});

	runTest(stream, "at() test", count, passed, [&] {
		String s("message"); // for capacity

		s = "abc";
		s.at(2) = 'x';

		bool set = s.size() == "abx"_len && strcmp(s.data(), "abx") == 0;
		bool cap = (s.capacity() >= 7);
		stream << s << " cap: " << s.capacity() << ", size: " << s.size();
		return set && cap;
	});

	runTest(stream, "begin() test", count, passed, [&] {
		String s("Exemplar");
		*s.begin() = 'e';

		bool b = s.size() == "exemplar"_len && strcmp(s.data(), "exemplar") == 0;
		bool c = *s.cbegin() == 'e';

		stream << s << " " << *s.cbegin();

		return b && c;
	});

	runTest(stream, "end() test", count, passed, [&] {
		String s("Exemparl");
		sprt::next_permutation(s.begin(), s.end());

		bool b = s.size() == "Exemplar"_len && strcmp(s.data(), "Exemplar") == 0;

		String c;
		sprt::copy(s.cbegin(), s.cend(), sprt::back_inserter(c));
		bool e = c.size() == "Exemplar"_len && strcmp(c.data(), "Exemplar") == 0;

		stream << c;

		return b && e;
	});

	runTest(stream, "rbegin() test", count, passed, [&] {
		String s("Exemplar!");
		*s.rbegin() = 'y';
		bool b = s.size() == "Exemplary"_len && strcmp(s.data(), "Exemplary") == 0;
		stream << s << " ";

		String c;
		sprt::copy(s.crbegin(), s.crend(), sprt::back_inserter(c));
		bool e = c.size() == "yralpmexE"_len && strcmp(c.data(), "yralpmexE") == 0;
		stream << c;

		return b && e;
	});

	runTest(stream, "rend() test", count, passed, [&] {
		String s("A man, a plan, a canal: Panama");

		String c1;
		sprt::copy(s.rbegin(), s.rend(), sprt::back_inserter(c1));

		bool b = c1.size() == "amanaP :lanac a ,nalp a ,nam A"_len
				&& strcmp(c1.data(), "amanaP :lanac a ,nalp a ,nam A") == 0;
		stream << c1;

		String c2;
		sprt::copy(s.crbegin(), s.crend(), sprt::back_inserter(c2));

		bool c = c2.size() == "amanaP :lanac a ,nalp a ,nam A"_len
				&& strcmp(c2.data(), "amanaP :lanac a ,nalp a ,nam A") == 0;

		return b && c;
	});

	runTest(stream, "empty() test", count, passed, [&] {
		String s;
		bool t1 = s.empty();
		stream << "'" << s << "', ";

		s = "Exemplar";
		bool t2 = !s.empty();
		stream << "'" << s << "', ";

		s = "";
		bool t3 = s.empty();
		stream << "'" << s << "'";

		return t1 && t2 && t3;
	});

	runTest(stream, "capacity() test", count, passed, [&] {
		String s{"Exemplar"};
		bool t1 = s.capacity() >= 8;
		stream << s.capacity() << " ";

		s += " is an example string.";
		bool t2 = s.capacity() >= 30;

		stream << s << " " << s.capacity();
		return t1 && t2;
	});

	runTest(stream, "reserve() test", count, passed, [&] {
		String s;
		typename String::size_type new_capacity{100u};
		bool t1 = (new_capacity > s.capacity());

		s.reserve(new_capacity);
		bool t2 = (new_capacity <= s.capacity());
		stream << s.capacity();
		return t1 && t2;
	});

	runTest(stream, "shrink_to_fit() test", count, passed, [&] {
		String s;
		bool t1 = s.capacity() == 0;
		stream << s.capacity() << ", ";
		s.resize(100);
		bool t2 = s.capacity() >= 100;
		stream << s.capacity() << ", ";
		s.clear();
		bool t3 = s.capacity() >= 100;
		stream << s.capacity() << ", ";
		s.shrink_to_fit();
		bool t4 = s.capacity() == 0;
		stream << s.capacity() << "";
		return t1 && t2 && t3 && t4;
	});

	runTest(stream, "clear() test", count, passed, [&] {
		String s{"Exemplar"};
		typename String::size_type const capacity = s.capacity();

		stream << "'" << s << "' " << capacity << " ";
		s.clear();
		stream << "'" << s << "' " << capacity;
		return (s.capacity() == capacity || s.capacity() == 0) && (s.empty()) && (s.size() == 0);
	});

	runTest(stream, "push_back() test", count, passed, [&] {
		String s("Exem");
		s.push_back('p');
		s.push_back('l');
		s.push_back('a');
		s.push_back('r');

		stream << s << " " << s.capacity() << " " << s.size();

		return s.size() == "Exemplar"_len && strcmp(s.data(), "Exemplar") == 0
				&& s.capacity() >= s.size();
	});

	runTest(stream, "pop_back() test", count, passed, [&] {
		String s("Exemplar");
		auto cap = s.capacity();
		s.pop_back();
		s.pop_back();
		s.pop_back();
		s.pop_back();

		stream << s << " " << s.capacity() << " " << s.size();

		return s.size() == "Exem"_len && strcmp(s.data(), "Exem") == 0 && s.capacity() == cap;
	});

	String a = "0123456789abcdefghij";
	runTest(stream, "substr(size_t) test", count, passed, [&] {
		String sub1 = a.substr(10);
		stream << sub1;
		return sub1.size() == "abcdefghij"_len && strcmp(sub1.data(), "abcdefghij") == 0;
	});

	runTest(stream, "substr(size_t, size_t) test", count, passed, [&] {
		String sub1 = a.substr(5, 3);
		stream << sub1;
		return sub1.size() == "567"_len && strcmp(sub1.data(), "567") == 0;
	});

	runTest(stream, "substr() extra size test", count, passed, [&] {
		String sub1 = a.substr(a.size() - 3, 50);
		stream << sub1;
		return sub1.size() == "hij"_len && strcmp(sub1.data(), "hij") == 0;
	});

	runTest(stream, "substr() extra pos test", count, passed, [&] {
		String sub1 = a.substr(a.size() + 3, 50);
		stream << sub1;
		return sub1.empty();
	});

	runTest(stream, "copy() test", count, passed, [&] {
		String foo("quuuux");
		char bar[7];
		foo.copy(bar, sizeof bar);
		bar[6] = '\0';
		stream << bar;
		return strcmp(bar, "quuuux") == 0;
	});

	runTest(stream, "replace() test", count, passed, [&] {
		String str("The quick brown fox jumps over the lazy dog.");
		str.replace(10, 5, "red"); // (5)
		str.replace(str.begin(), str.begin() + 3, 1, 'A');
		stream << str;
		return str.size() == "A quick red fox jumps over the lazy dog."_len
				&& strcmp(str.data(), "A quick red fox jumps over the lazy dog.") == 0;
	});

	runTest(stream, "resize() truncate test", count, passed, [&] {
		String str("Where is the end?");
		str.resize(8);
		stream << str;
		return str.size() == "Where is"_len && strcmp(str.data(), "Where is") == 0;
	});

	// Past the size a block stays zero: shrinking zeroes what it drops, not the whole capacity.
	runTest(stream, "resize() truncate of a large string zeroes what it drops", count, passed, [&] {
		String str;
		str.resize(4'096, 'x');
		str.resize(8);
		bool zero = true;
		for (size_t i = 8; i < 4'096; ++i) { zero = zero && str.data()[i] == 0; }
		str.append("tail");
		return zero && str.size() == 12 && strcmp(str.data(), "xxxxxxxxtail") == 0;
	});

	runTest(stream, "clear() of a large string zeroes what it held", count, passed, [&] {
		String str;
		str.resize(4'096, 'y');
		str.clear();
		bool zero = true;
		for (size_t i = 0; i < 4'096; ++i) { zero = zero && str.data()[i] == 0; }
		str.append("again");
		return zero && str.size() == 5 && strcmp(str.data(), "again") == 0;
	});

	runTest(stream, "resize() fill test", count, passed, [&] {
		String str("Ha");
		str.resize(8, 'a');
		stream << str;
		return str.size() == "Haaaaaaa"_len && strcmp(str.data(), "Haaaaaaa") == 0;
	});

	s = "This is an example";

	runTest(stream, "Erase range test", count, passed, [&] {
		s.erase(0, 5); // Erase "This "
		stream << s;
		return s.size() == "is an example"_len && strcmp(s.data(), "is an example") == 0;
	});

	runTest(stream, "Erase c-string test", count, passed, [&] {
		s.erase(sprt::find(s.begin(), s.end(), ' '));
		stream << s;
		return s.size() == "isan example"_len && strcmp(s.data(), "isan example") == 0;
	});

	runTest(stream, "Erase string test", count, passed, [&] {
		s.erase(s.find(' '));
		stream << s;
		return s.size() == "isan"_len && strcmp(s.data(), "isan") == 0;
	});

	s = "xmplr";

	runTest(stream, "Insert range test", count, passed, [&] {
		s.insert(0, 1, 'E');
		stream << s;
		return s.size() == "Exmplr"_len && strcmp(s.data(), "Exmplr") == 0;
	});

	runTest(stream, "Insert c-string test", count, passed, [&] {
		s.insert(2, "e");
		stream << s;
		return s.size() == "Exemplr"_len && strcmp(s.data(), "Exemplr") == 0;
	});

	runTest(stream, "Insert string test", count, passed, [&] {
		s.insert(6, String("a"));
		stream << s;
		return s.size() == "Exemplar"_len && strcmp(s.data(), "Exemplar") == 0;
	});

	runTest(stream, "Insert string range test", count, passed, [&] {
		s.insert(8, String(" is an example string."), 0, 14);
		stream << s;
		return s.size() == "Exemplar is an example"_len
				&& strcmp(s.data(), "Exemplar is an example") == 0;
	});

	runTest(stream, "Insert iterator test", count, passed, [&] {
		s.insert(s.cbegin() + s.find_first_of('n') + 1, ':');
		stream << s;
		return s.size() == "Exemplar is an: example"_len
				&& strcmp(s.data(), "Exemplar is an: example") == 0;
	});

	runTest(stream, "Insert iterator with count test", count, passed, [&] {
		s.insert(s.cbegin() + s.find_first_of(':') + 1, 2, '=');
		stream << s;
		return s.size() == "Exemplar is an:== example"_len
				&& strcmp(s.data(), "Exemplar is an:== example") == 0;
	});

	runTest(stream, "Insert iterator range test", count, passed, [&] {
		String seq = " string";
		s.insert(s.begin() + s.find_last_of('e') + 1, sprt::begin(seq), sprt::end(seq));
		stream << s;
		return s.size() == "Exemplar is an:== example string"_len
				&& strcmp(s.data(), "Exemplar is an:== example string") == 0;
	});

	runTest(stream, "Insert iterator InitList test", count, passed, [&] {
		String seq = " string";
		s.insert(s.cbegin() + s.find_first_of('g') + 1, {'.'});
		stream << s;
		return s.size() == "Exemplar is an:== example string."_len
				&& strcmp(s.data(), "Exemplar is an:== example string.") == 0;
	});

	String output;

	runTest(stream, "Append fill test", count, passed, [&] {
		output.append(3, '*');
		stream << output;
		return output.size() == "***"_len && strcmp(output.data(), "***") == 0;
	});

	runTest(stream, "Append string test", count, passed, [&] {
		String str = "string";
		output.append(str);
		stream << output;
		return output.size() == "***string"_len && strcmp(output.data(), "***string") == 0;
	});

	runTest(stream, "Append substring test", count, passed, [&] {
		String str = "string";
		output.append(str, 3, 3);
		stream << output;
		return output.size() == "***stringing"_len && strcmp(output.data(), "***stringing") == 0;
	});

	runTest(stream, "Append c-arr test", count, passed, [&] {
		const char carr[] = "Two and one";
		output.append(1, ' ').append(carr, 4);
		stream << output;
		return output.size() == "***stringing Two "_len
				&& strcmp(output.data(), "***stringing Two ") == 0;
	});

	runTest(stream, "Append c-string test", count, passed, [&] {
		const char *cptr = "C-string";
		output.append(cptr);
		stream << output;
		return output.size() == "***stringing Two C-string"_len
				&& strcmp(output.data(), "***stringing Two C-string") == 0;
	});

	runTest(stream, "Append range test", count, passed, [&] {
		const char carr[] = "Two and one";
		output.append(&carr[3], sprt::end(carr));
		stream << output;
		return output.size() == "***stringing Two C-string and one"_len
				&& strcmp(output.data(), "***stringing Two C-string and one") == 0;
	});

	runTest(stream, "Append InitList test", count, passed, [&] {
		output.append({' ', 'l', 'i', 's', 't'});
		stream << output;
		return output.size() == "***stringing Two C-string and one list"_len
				&& strcmp(output.data(), "***stringing Two C-string and one list") == 0;
	});

	String str;

	runTest(stream, "operator+=(const char *) test", count, passed, [&] {
		str += "This";
		stream << str;
		return str.size() == "This"_len && strcmp(str.data(), "This") == 0;
	});

	runTest(stream, "operator+=(const String &) test", count, passed, [&] {
		str += String(" is ");
		stream << str;
		return str.size() == "This is "_len && strcmp(str.data(), "This is ") == 0;
	});

	runTest(stream, "operator+=(char) test", count, passed, [&] {
		str += 'a';
		stream << str;
		return str.size() == "This is a"_len && strcmp(str.data(), "This is a") == 0;
	});

	runTest(stream, "operator+=(InitList) test", count, passed, [&] {
		str += {' ', 's', 't', 'r', 'i', 'n', 'g', '.'};
		stream << str;
		return str.size() == "This is a string."_len
				&& strcmp(str.data(), "This is a string.") == 0;
	});

	runTest(stream, "operator+=(double) test", count, passed, [&] {
	// This SHOULD produce warning, but works with well-defined behavior
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wliteral-conversion"
		str += 76.85;
		stream << str;
		return str.size() == "This is a string.L"_len
				&& strcmp(str.data(), "This is a string.L") == 0;
#pragma clang diagnostic pop
	});

	runTest(stream, "Empty comparation test", count, passed, [&] {
		String emptyString;
		String nonEmptyString("nonEmptyString");

		return nonEmptyString.compare(emptyString) > 0;
	});

	stream << "String tests: " << passed << " / " << count << "\n";
}

void performMallocStringTests() { performStringTests<__malloc_string>(); }

} // namespace sprt
