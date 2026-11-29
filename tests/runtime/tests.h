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

#ifndef TESTS_RUNTIME_TESTS_H_
#define TESTS_RUNTIME_TESTS_H_

namespace sprt::test {

// Counts a reported failure and returns `text` unchanged, so it can stand in for the literal that
// reports it; main() exits with 1 once any failure was counted.
const char *failed(const char *text);

unsigned getFailedCount();

} // namespace sprt::test

namespace sprt {

void performUnameTest();
void performUnistdTest();
void performDirTest();
void performLinkTest();
void performFcntlTest();
void performMemalignTest();
void performMemalignMacroTest();
void performMallocThreadsTest();
void performEmutlsThreadsTest();
void performSchedAffinityTest();
void performFlockTest();
void performPlockThreadsTest();
void performAtFunctionsTest();
void performSetjmpTest();
void performLocaleTest();
void performWasm64AbiTest();
void performWasm64HighMemTest();
void performWasmVfsTest();

void performPthreadCreateTest();
void performPthreadMutexTest();
void performPthreadCondTest();
void performPthreadRwlockTest();
void performPthreadBarrierTest();
void performPthreadSpinlockTest();

void performLibcTimeTest();

void performMallocStringTests();

void performMallocUnorderedMapTests();
void performMallocUnorderedSetTests();
void performIntSetTests();
void performMallocListTests();
void performThreadTests();
void performQlockTest();
void performMallocForwardListTests();
void performSortTests();
void performMallocVectorTests();
void performConstexprTest();
void performSharedMutexStressTests();
void performBitsetTests();
void performRttiTests();

void performRefTests();
void performDispatchTests();
void performBusTests();
void performWatchFileTests();
void performAddressWaitTests();
void performProcessTests();
void performFileTests();
void performSocketTests();
void performUnicodeTests();
void performUnicodeCaseConformanceTests();
void performWordBreakConformanceTests();

void performCollationTests();

void performCollationConformanceTests();

void performCollationBench();
void performDtoaTests();
void performGeomTests();
void performGeomSimdTests();
void performIdnTests();
void performIdnConformanceTests();

} // namespace sprt

#endif // TESTS_RUNTIME_TESTS_H_
