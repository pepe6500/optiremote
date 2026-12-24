#include "DirectCode.h"
#include <cstdio>

using panel::directCodeFromShareUrl;

static int failures = 0;
static void check(bool ok, int line) {
    if (!ok) {
        std::printf("FAIL line %d\n", line);
        ++failures;
    }
}

int main() {
    check(directCodeFromShareUrl(L"http://192.0.2.10:7444/t/A3K9M7") == L"A3K9M7", __LINE__);
    check(directCodeFromShareUrl(L"HTTP://192.0.2.10:7444/T/A3K9M7") == L"A3K9M7", __LINE__);
    check(directCodeFromShareUrl(L"http://192.0.2.10:7444/?token=A3K9M7").empty(), __LINE__);
    check(directCodeFromShareUrl(L"http://192.0.2.10:7444").empty(), __LINE__);
    check(directCodeFromShareUrl(L"").empty(), __LINE__);
    check(directCodeFromShareUrl(L"http://192.0.2.10:7444/t/").empty(), __LINE__);
    check(directCodeFromShareUrl(L"http://192.0.2.10:7444/t/A3K9").empty(), __LINE__);
    if (failures == 0)
        std::printf("test_direct_code passed\n");
    return failures == 0 ? 0 : 1;
}
