/* Modern Finder alias data-fork layout is independently documented by
 * Mac::Alias::Format and its public t/eg/folder.alias native fixture:
 * https://github.com/johannessen/perl-mac-alias
 * Unlike legacy resource-only aliases, these do not require an alis resource.
 */
#include <sys/xattr.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>

static NSData *bookmarkFromAliasData(NSData *data)
{
    static const unsigned char magic[16] = {'b','o','o','k',0,0,0,0,'m','a','r','k',0,0,0,0};
    if ([data length] < 56 || memcmp([data bytes], magic, sizeof(magic))) return data;
    const unsigned char *bytes = [data bytes];
    uint32_t start = bookmarkRead32(bytes + 16), duplicate = bookmarkRead32(bytes + 20), length = bookmarkRead32(bytes + 24);
    if (start < 56 || start != duplicate || start > [data length] || length != [data length] - start || length > UINT32_MAX - 64) return nil;
    NSMutableData *result = [NSMutableData dataWithLength:64];
    [result replaceBytesInRange:NSMakeRange(0, 4) withBytes:"book"];
    bookmarkStore32(result, 4, length + 64);
    bookmarkStore32(result, 8, bookmarkRead32(bytes + 28));
    bookmarkStore32(result, 12, 64);
    [result appendBytes:bytes + start length:length];
    return result;
}

static Boolean bookmarkWriteFile(CFDataRef bookmark, CFURLRef url, CFURLBookmarkFileCreationOptions options, CFErrorRef *error)
{
    NSDictionary *items = bookmarkRead((NSData *)bookmark);
    NSNumber *creation = bookmarkItem(items, 0xd010);
    if (!items || !bookmarkIsNumber(creation) || !([creation unsignedLongValue] & (1UL << 10))) {
        bookmarkError(error, 259); return false;
    }
    if (!url || ![(NSURL *)url isFileURL]) { bookmarkError(error, 256); return false; }
    if (options) { bookmarkPOSIXError(error, ENOTSUP); return false; }
    const unsigned char *bytes = CFDataGetBytePtr(bookmark);
    NSUInteger size = CFDataGetLength(bookmark);
    uint32_t header = bookmarkRead32(bytes + 12);
    if (size - header > UINT32_MAX - 56) { bookmarkPOSIXError(error, EFBIG); return false; }
    uint32_t length = (uint32_t)(size - header);
    NSMutableData *alias = [NSMutableData dataWithLength:56];
    static const unsigned char magic[16] = {'b','o','o','k',0,0,0,0,'m','a','r','k',0,0,0,0};
    [alias replaceBytesInRange:NSMakeRange(0, 16) withBytes:magic];
    bookmarkStore32(alias, 16, 56);
    bookmarkStore32(alias, 20, 56);
    bookmarkStore32(alias, 24, length);
    bookmarkStore32(alias, 28, bookmarkRead32(bytes + 8));
    [alias appendBytes:bytes + header length:length];
    NSString *destination = [(NSURL *)url path];
    if (!destination || [destination lengthOfBytesUsingEncoding:NSUTF8StringEncoding] != strlen([destination UTF8String])) {
        bookmarkError(error, 256); return false;
    }
    uuid_t nonce;
    uuid_string_t suffix;
    uuid_generate(nonce);
    uuid_unparse(nonce, suffix);
    char temporaryName[sizeof(".bookmark-") + sizeof(suffix)];
    snprintf(temporaryName, sizeof(temporaryName), ".bookmark-%s", suffix);
    NSString *temporary = [[destination stringByDeletingLastPathComponent] stringByAppendingPathComponent:bookmarkUTF8(temporaryName, strlen(temporaryName))];
    int fd = open([temporary fileSystemRepresentation], O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0) { bookmarkPOSIXError(error, errno); return false; }
    int failure = 0;
    const unsigned char *cursor = [alias bytes];
    NSUInteger remaining = [alias length];
    while (remaining) {
        ssize_t written = write(fd, cursor, remaining);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { failure = written < 0 ? errno : EIO; break; }
        cursor += written;
        remaining -= written;
    }
    /* Finder flags are big-endian; 0x8000 is kIsAlias. No fabricated resource
     * fork or copied target type/creator codes are needed for a modern alias. */
    unsigned char finderInfo[32] = {0};
    finderInfo[8] = 0x80;
    if (!failure && fsetxattr(fd, "com.apple.FinderInfo", finderInfo, sizeof(finderInfo), 0, 0) < 0) failure = errno;
    if (!failure && fsync(fd) < 0) failure = errno;
    if (close(fd) < 0 && !failure) failure = errno;
    if (!failure && rename([temporary fileSystemRepresentation], [destination fileSystemRepresentation]) < 0) failure = errno;
    if (failure) {
        unlink([temporary fileSystemRepresentation]);
        bookmarkPOSIXError(error, failure);
        return false;
    }
    return true;
}
