#import <Foundation/Foundation.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <string.h>

static int failures;
static void check(Boolean condition, const char* name)
{
    printf("BOOKMARK_CHECK=%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) ++failures;
}

int main(void)
{
    NSAutoreleasePool* pool = [[NSAutoreleasePool alloc] init];
    CFURLRef original = CFURLCreateWithString(NULL, CFSTR("https://example.invalid/document?q=value#part"), NULL);
    CFErrorRef error = NULL;
    CFDataRef data = CFURLCreateBookmarkData(NULL, original, 0, NULL, NULL, &error);
    check(data != NULL && error == NULL, "nonfile-create");
    if (error) { CFRelease(error); error = NULL; }
    if (data) {
        Boolean stale = true;
        CFURLRef resolved = CFURLCreateByResolvingBookmarkData(NULL, data,
            kCFURLBookmarkResolutionWithoutUIMask | kCFURLBookmarkResolutionWithoutMountingMask,
            NULL, NULL, &stale, &error);
        check(resolved && CFEqual(CFURLGetString(resolved), CFURLGetString(original)) && !stale && !error,
            "nonfile-resolves-original-url");
        if (resolved) CFRelease(resolved);
        if (error) { CFRelease(error); error = NULL; }
        CFIndex length = CFDataGetLength(data);
        CFIndex boundaries[] = {0, 1, 15, 31, 47, 63, length - 1};
        for (unsigned int i = 0; i < sizeof(boundaries) / sizeof(boundaries[0]); ++i) {
            if (boundaries[i] >= length) continue;
            CFDataRef truncated = CFDataCreate(NULL, CFDataGetBytePtr(data), boundaries[i]);
            resolved = CFURLCreateByResolvingBookmarkData(NULL, truncated, 0, NULL, NULL, NULL, &error);
            check(!resolved && error != NULL, "truncated-bookmark-is-an-error");
            if (resolved) CFRelease(resolved);
            if (error) { CFRelease(error); error = NULL; }
            CFRelease(truncated);
        }
        CFMutableDataRef corrupt = CFDataCreateMutableCopy(NULL, 0, data);
        UInt8* bytes = CFDataGetMutableBytePtr(corrupt);
        memset(bytes, 0xff, 4);
        resolved = CFURLCreateByResolvingBookmarkData(NULL, corrupt, 0, NULL, NULL, NULL, &error);
        check(!resolved && error != NULL, "unrecognized-format-is-an-error");
        if (resolved) CFRelease(resolved);
        if (error) { CFRelease(error); error = NULL; }
        CFRelease(corrupt);
        CFRelease(data);
    }
    check(!CFURLStartAccessingSecurityScopedResource(original), "ordinary-url-does-not-acquire-security-authority");
    CFURLStopAccessingSecurityScopedResource(original);
    CFRelease(original);
    printf("BOOKMARK_FAILURES=%d\n", failures);
    if (!failures) puts("BOOKMARK_SMOKE=PASS");
    [pool drain];
    return failures ? 1 : 0;
}
