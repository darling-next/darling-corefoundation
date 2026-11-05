#import <Foundation/Foundation.h>
#include <CoreFoundation/CFURLEnumerator.h>
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static int failures;

static void require(int condition, const char *what)
{
    printf("CFVOLUME_CHECK=%s %s\n", condition ? "PASS" : "FAIL", what);
    if (!condition) ++failures;
}

static int run_tool(char *const arguments[])
{
    pid_t child;
    int result = posix_spawn(&child, arguments[0], NULL, NULL, arguments, environ);
    if (result != 0) return result;
    int status;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) return errno;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static int same_contents(const char *left, const char *right)
{
    FILE *a = fopen(left, "rb");
    FILE *b = fopen(right, "rb");
    if (a == NULL || b == NULL) {
        if (a != NULL) fclose(a);
        if (b != NULL) fclose(b);
        return 0;
    }
    int match = 1;
    for (;;) {
        int x = fgetc(a), y = fgetc(b);
        if (x != y) { match = 0; break; }
        if (x == EOF) break;
    }
    if (ferror(a) || ferror(b)) match = 0;
    fclose(a);
    fclose(b);
    return match;
}

static CFURLRef find_volume(const char *mount, int check_properties)
{
    CFStringRef key = kCFURLIsDirectoryKey;
    CFArrayRef keys = check_properties ? CFArrayCreate(NULL, (const void **)&key, 1, &kCFTypeArrayCallBacks) : NULL;
    CFURLEnumeratorOptions options = kCFURLEnumeratorDescendRecursively |
        kCFURLEnumeratorSkipPackageContents | kCFURLEnumeratorSkipInvisibles;
    CFURLEnumeratorRef enumerator = CFURLEnumeratorCreateForMountedVolumes(NULL, options, keys);
    if (keys != NULL) CFRelease(keys);
    require(enumerator != NULL, "create real volume iterator");
    if (enumerator == NULL) return NULL;
    CFURLRef found = NULL;
    CFURLEnumeratorResult result = kCFURLEnumeratorError;
    int matches = 0;
    for (int step = 0; step < 4096; ++step) {
        CFURLRef url = NULL;
        CFErrorRef error = NULL;
        result = CFURLEnumeratorGetNextURL(enumerator, &url, &error);
        if (result == kCFURLEnumeratorEnd) break;
        if (result != kCFURLEnumeratorSuccess) {
            require(0, "enumeration completes without a filesystem error");
            if (error != NULL) CFRelease(error);
            break;
        }
        require(CFURLEnumeratorGetDescendentLevel(enumerator) == 0, "directory flags do not recurse through a volume");
        char path[4096];
        if (CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)) && strcmp(path, mount) == 0) {
            ++matches;
            if (found == NULL) found = (CFURLRef)CFRetain(url);
            if (check_properties) {
                CFTypeRef directory = NULL;
                CFErrorRef property_error = NULL;
                Boolean copied = CFURLCopyResourcePropertyForKey(url, kCFURLIsDirectoryKey, &directory, &property_error);
                require(copied && directory != NULL && CFEqual(directory, kCFBooleanTrue), "mounted URL prefetch describes a real directory");
                if (directory != NULL) CFRelease(directory);
                if (property_error != NULL) CFRelease(property_error);
            }
        }
        CFURLEnumeratorSkipDescendents(enumerator);
    }
    require(result == kCFURLEnumeratorEnd, "iterator reaches its completed end state");
    require(matches <= 1, "one mount produces one volume URL");
    CFRelease(enumerator);
    return found;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 64;
    @autoreleasepool {
        char mount[160];
        snprintf(mount, sizeof(mount), "/Volumes/cfurl volume %ld", (long)getpid());
        char *attach[] = { "/usr/bin/hdiutil", "attach", "-readonly", "-mountpoint", mount, argv[1], NULL };
        int attached = run_tool(attach);
        require(attached == 0, "attach genuine owned HFS image");
        if (attached != 0) return 1;

        CFURLRef mounted = find_volume(mount, 1);
        require(mounted != NULL, "enumerator returns guest-visible mount path with spaces");
        if (mounted != NULL) {
            char path[4096];
            Boolean represented = CFURLGetFileSystemRepresentation(mounted, true, (UInt8 *)path, sizeof(path));
            int length = represented ? (int)strlen(path) : 0;
            int appended = length > 0 ? snprintf(path + length, sizeof(path) - (size_t)length, "/payload.txt") : -1;
            require(represented && appended > 0 && (size_t)appended < sizeof(path) - (size_t)length && same_contents(path, argv[2]),
                "retained Get URL survives iterator release and reads actual mounted payload");
            CFRelease(mounted);
        }

        CFURLEnumeratorRef references = CFURLEnumeratorCreateForMountedVolumes(NULL, kCFURLEnumeratorGenerateFileReferenceURLs, NULL);
        require(references != NULL, "create reference-requesting volume iterator");
        if (references != NULL) {
            CFURLRef url = NULL;
            CFErrorRef error = NULL;
            CFURLEnumeratorResult result = CFURLEnumeratorGetNextURL(references, &url, &error);
            require((result == kCFURLEnumeratorSuccess && url != NULL && CFURLIsFileReferenceURL(url)) ||
                (result == kCFURLEnumeratorError && error != NULL), "reference option never silently returns a path URL");
            if (error != NULL) CFRelease(error);
            CFRelease(references);
        }

        char *detach[] = { "/usr/bin/hdiutil", "detach", mount, NULL };
        int detached = run_tool(detach);
        require(detached == 0, "detach genuine mounted image");
        if (detached == 0) {
            CFURLRef stale = find_volume(mount, 0);
            require(stale == NULL, "fresh iterator does not return detached volume");
            if (stale != NULL) CFRelease(stale);
        }
        printf("CFURL_MOUNTED_VOLUMES=%s\n", failures == 0 ? "PASS" : "FAIL");
        return failures == 0 ? 0 : 1;
    }
}
