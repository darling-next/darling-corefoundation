/* Apple bookmark records, not a private persistence format.
 * Reuse investigation: upstream Darling and the vendored Swift CoreFoundation
 * have no implementation. mac_alias documents the record encoding, but its
 * Python/macOS backend cannot be linked here. Filesystem identity is obtained
 * from getattrlist; unavailable identity must not be synthesized.
 */
#import <Foundation/NSData.h>
#import <Foundation/NSArray.h>
#import <Foundation/NSDictionary.h>
#import <Foundation/NSNumber.h>
#import <Foundation/NSDate.h>
#import <Foundation/NSError.h>
#import <Foundation/NSNull.h>
#include <CoreFoundation/CFByteOrder.h>
#include <CoreFoundation/CFNumber.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <uuid/uuid.h>
#include <errno.h>
#include <string.h>
#include <limits.h>
#include <math.h>

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *context);

/* CoreFoundation must not depend on Foundation's abstract NSString/NSNumber
 * classes. Construct its own toll-free values on both Objective-C ABIs. */
static NSString *bookmarkUTF8(const void *bytes, NSUInteger length)
{
    return [(NSString *)CFStringCreateWithBytes(NULL, bytes, length, kCFStringEncodingUTF8, false) autorelease];
}

static NSNumber *bookmarkInteger(int64_t value)
{
    return [(NSNumber *)CFNumberCreate(NULL, kCFNumberSInt64Type, &value) autorelease];
}

static NSNumber *bookmarkReal(double value)
{
    return [(NSNumber *)CFNumberCreate(NULL, kCFNumberDoubleType, &value) autorelease];
}

static BOOL bookmarkIsString(id value)
{
    return value && CFGetTypeID((CFTypeRef)value) == CFStringGetTypeID();
}

static BOOL bookmarkIsNumber(id value)
{
    if (!value) return NO;
    CFTypeID type = CFGetTypeID((CFTypeRef)value);
    return type == CFNumberGetTypeID() || type == CFBooleanGetTypeID();
}

static void bookmarkError(CFErrorRef *error, NSInteger code)
{
    if (error) *error = (CFErrorRef)[[NSError alloc] initWithDomain:NSCocoaErrorDomain code:code userInfo:nil];
}

static void bookmarkPOSIXError(CFErrorRef *error, int code)
{
    if (error) *error = (CFErrorRef)[[NSError alloc] initWithDomain:NSPOSIXErrorDomain code:code userInfo:nil];
}

static uint32_t bookmarkRead32(const unsigned char *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return CFSwapInt32LittleToHost(value);
}

static void bookmarkAppend32(NSMutableData *data, uint32_t value)
{
    value = CFSwapInt32HostToLittle(value);
    [data appendBytes:&value length:4];
}

static void bookmarkStore32(NSMutableData *data, NSUInteger offset, uint32_t value)
{
    value = CFSwapInt32HostToLittle(value);
    [data replaceBytesInRange:NSMakeRange(offset, 4) withBytes:&value];
}

/* Readers are bounded independently of the input's advertised lengths. In
 * particular, array references may point backwards and may contain cycles. */
static id bookmarkReadValue(NSData *data, NSUInteger header, uint32_t offset, unsigned depth, NSMutableDictionary *cache);

static id bookmarkReadValueUncached(NSData *data, NSUInteger header, uint32_t offset, unsigned depth, NSMutableDictionary *cache)
{
    NSUInteger size = [data length];
    if (depth > 32 || header > size || offset > size - header || size - header - offset < 8) return nil;
    const unsigned char *bytes = [data bytes];
    NSUInteger at = header + offset;
    uint32_t length = bookmarkRead32(bytes + at), type = bookmarkRead32(bytes + at + 4);
    if (length > size - at - 8) return nil;
    const unsigned char *p = bytes + at + 8;
    switch (type) {
        case 0x101:
            return bookmarkUTF8(p, length);
        case 0x201:
            return [NSData dataWithBytes:p length:length];
        case 0x301:
            return length == 1 ? bookmarkInteger((int8_t)p[0]) : nil;
        case 0x302: {
            uint16_t n;
            if (length != 2) return nil;
            memcpy(&n, p, 2);
            return bookmarkInteger((int16_t)CFSwapInt16LittleToHost(n));
        }
        case 0x303:
            return length == 4 ? bookmarkInteger((int32_t)bookmarkRead32(p)) : nil;
        case 0x304: {
            uint64_t n;
            if (length != 8) return nil;
            memcpy(&n, p, 8);
            return bookmarkInteger((int64_t)CFSwapInt64LittleToHost(n));
        }
        case 0x305: {
            if (length != 4) return nil;
            uint32_t bits = bookmarkRead32(p);
            float number;
            memcpy(&number, &bits, 4);
            return bookmarkReal(number);
        }
        case 0x306: {
            if (length != 8) return nil;
            uint64_t bits;
            double number;
            memcpy(&bits, p, 8);
            bits = CFSwapInt64LittleToHost(bits);
            memcpy(&number, &bits, 8);
            return bookmarkReal(number);
        }
        case 0x400: {
            uint64_t n;
            double seconds;
            if (length != 8) return nil;
            memcpy(&n, p, 8);
            n = CFSwapInt64BigToHost(n);
            memcpy(&seconds, &n, 8);
            if (!isfinite(seconds)) return nil;
            return [NSDate dateWithTimeIntervalSinceReferenceDate:seconds];
        }
        case 0x500: return length == 0 ? (id)kCFBooleanFalse : nil;
        case 0x501: return length == 0 ? (id)kCFBooleanTrue : nil;
        case 0x601: {
            if (length % 4) return nil;
            NSMutableArray *result = [NSMutableArray arrayWithCapacity:length / 4];
            for (uint32_t i = 0; i < length; i += 4) {
                id value = bookmarkReadValue(data, header, bookmarkRead32(p + i), depth + 1, cache);
                if (!value) return nil;
                [result addObject:value];
            }
            return result;
        }
        case 0x701: {
            if (length % 8) return nil;
            NSMutableDictionary *result = [NSMutableDictionary dictionaryWithCapacity:length / 8];
            for (uint32_t i = 0; i < length; i += 8) {
                id key = bookmarkReadValue(data, header, bookmarkRead32(p + i), depth + 1, cache);
                id value = bookmarkReadValue(data, header, bookmarkRead32(p + i + 4), depth + 1, cache);
                if (!bookmarkIsString(key) || !value) return nil;
                [result setObject:value forKey:key];
            }
            return result;
        }
        case 0x901: {
            NSString *string = bookmarkUTF8(p, length);
            return string ? [NSURL URLWithString:string] : nil;
        }
        default: return nil;
    }
}

static id bookmarkReadValue(NSData *data, NSUInteger header, uint32_t offset, unsigned depth, NSMutableDictionary *cache)
{
    NSNumber *key = bookmarkInteger(offset);
    id cached = [cache objectForKey:key];
    if (cached) return cached == [NSNull null] ? nil : cached;
    /* Mark in-progress records before following references: cycles fail,
     * while shared records are decoded only once. */
    [cache setObject:[NSNull null] forKey:key];
    id value = bookmarkReadValueUncached(data, header, offset, depth, cache);
    if (value) [cache setObject:value forKey:key];
    return value;
}

static NSDictionary *bookmarkRead(NSData *data)
{
    if (![data isKindOfClass:[NSData class]] || [data length] < 20) return nil;
    const unsigned char *bytes = [data bytes];
    NSUInteger size = [data length];
    if (memcmp(bytes, "book", 4) && memcmp(bytes, "alis", 4)) return nil;
    if (bookmarkRead32(bytes + 4) != size) return nil;
    uint32_t header = bookmarkRead32(bytes + 12);
    if (header < 16 || header > size - 4) return nil;
    uint32_t offset = bookmarkRead32(bytes + header);
    NSMutableDictionary *result = [NSMutableDictionary dictionary];
    NSMutableDictionary *cache = [NSMutableDictionary dictionary];
    /* The primary TOC is sufficient for the target; chained TOCs describe
     * intermediary disk images and are not silently merged into this one. */
    if (offset > size - header || size - header - offset < 20) return nil;
    NSUInteger at = header + offset;
    if (bookmarkRead32(bytes + at + 4) != 0xfffffffeU) return nil;
    uint32_t count = bookmarkRead32(bytes + at + 16);
    if (count > (size - at - 20) / 12) return nil;
    if (bookmarkRead32(bytes + at) != (uint64_t)count * 12 + 12) return nil;
    for (uint32_t i = 0; i < count; ++i) {
        const unsigned char *entry = bytes + at + 20 + 12 * i;
        uint32_t rawKey = bookmarkRead32(entry);
        id key = rawKey & 0x80000000U ? bookmarkReadValue(data, header, rawKey & 0x7fffffffU, 0, cache) : bookmarkInteger(rawKey);
        if (!key || (rawKey & 0x80000000U && !bookmarkIsString(key))) return nil;
        uint32_t valueOffset = bookmarkRead32(entry + 4);
        if (valueOffset > size - header || size - header - valueOffset < 8) return nil;
        uint32_t valueLength = bookmarkRead32(bytes + header + valueOffset);
        uint32_t valueType = bookmarkRead32(bytes + header + valueOffset + 4);
        if (valueLength > size - header - valueOffset - 8) return nil;
        id value = bookmarkReadValue(data, header, valueOffset, 0, cache);
        /* Unknown record types are extensible. A malformed record of a
         * supported type, including cyclic references, invalidates the input. */
        if (!value && (valueType == 0x101 || valueType == 0x201 ||
            (valueType >= 0x301 && valueType <= 0x306) || valueType == 0x400 ||
            valueType == 0x500 || valueType == 0x501 || valueType == 0x601 ||
            valueType == 0x701 || valueType == 0x901)) return nil;
        if (value) [result setObject:value forKey:key];
    }
    return result;
}

static id bookmarkItem(NSDictionary *items, uint32_t key)
{
    return [items objectForKey:bookmarkInteger(key)];
}

static void bookmarkSet(NSMutableDictionary *items, uint32_t key, id value)
{
    if (value) [items setObject:value forKey:bookmarkInteger(key)];
}

static uint32_t bookmarkEncodeValue(NSMutableData *data, id value)
{
    uint32_t type;
    NSData *payload = nil;
    NSMutableData *temporary = nil;
    if (bookmarkIsString(value)) {
        type = 0x101;
        payload = [value dataUsingEncoding:NSUTF8StringEncoding];
    } else if ([value isKindOfClass:[NSData class]]) {
        type = 0x201;
        payload = value;
    } else if ([value isKindOfClass:[NSURL class]]) {
        type = 0x901;
        payload = [[value absoluteString] dataUsingEncoding:NSUTF8StringEncoding];
    } else if ([value isKindOfClass:[NSDate class]]) {
        type = 0x400;
        double seconds = [value timeIntervalSinceReferenceDate];
        uint64_t bits;
        memcpy(&bits, &seconds, 8);
        bits = CFSwapInt64HostToBig(bits);
        payload = [NSData dataWithBytes:&bits length:8];
    } else if (bookmarkIsNumber(value)) {
        if (CFGetTypeID((CFTypeRef)value) == CFBooleanGetTypeID()) {
            type = [value boolValue] ? 0x501 : 0x500;
            payload = [NSData data];
        } else if (CFNumberIsFloatType((CFNumberRef)value)) {
            type = 0x306;
            double number = [value doubleValue];
            uint64_t bits;
            memcpy(&bits, &number, 8);
            bits = CFSwapInt64HostToLittle(bits);
            payload = [NSData dataWithBytes:&bits length:8];
        } else {
            type = 0x304;
            uint64_t bits = CFSwapInt64HostToLittle([value longLongValue]);
            payload = [NSData dataWithBytes:&bits length:8];
        }
    } else if ([value isKindOfClass:[NSArray class]]) {
        type = 0x601;
        temporary = [NSMutableData data];
        for (id item in value) {
            uint32_t offset = bookmarkEncodeValue(data, item);
            if (!offset) return 0;
            bookmarkAppend32(temporary, offset);
        }
        payload = temporary;
    } else return 0;
    if (!payload || [data length] > UINT32_MAX - 8 || [payload length] > UINT32_MAX - [data length] - 8) return 0;
    uint32_t offset = (uint32_t)[data length] - 64;
    bookmarkAppend32(data, (uint32_t)[payload length]);
    bookmarkAppend32(data, type);
    [data appendData:payload];
    while ([data length] % 4) [data increaseLengthBy:1];
    return offset;
}

static NSData *bookmarkEncode(NSDictionary *items)
{
    NSMutableData *data = [NSMutableData dataWithLength:68];
    NSMutableDictionary *entries = [NSMutableDictionary dictionary];
    for (id key in items) {
        uint32_t rawKey;
        if (bookmarkIsString(key)) {
            rawKey = bookmarkEncodeValue(data, key);
            if (!rawKey || rawKey & 0x80000000U) return nil;
            rawKey |= 0x80000000U;
        } else rawKey = [key unsignedIntValue];
        uint32_t offset = bookmarkEncodeValue(data, [items objectForKey:key]);
        if (!offset) return nil;
        [entries setObject:bookmarkInteger(offset) forKey:bookmarkInteger(rawKey)];
    }
    uint32_t toc = (uint32_t)[data length] - 64;
    NSArray *keys = [[entries allKeys] sortedArrayUsingSelector:@selector(compare:)];
    if ([data length] > UINT32_MAX - 20 || [keys count] > (UINT32_MAX - [data length] - 20) / 12) return nil;
    bookmarkAppend32(data, (uint32_t)[keys count] * 12 + 12);
    bookmarkAppend32(data, 0xfffffffeU);
    bookmarkAppend32(data, 1);
    bookmarkAppend32(data, 0);
    bookmarkAppend32(data, (uint32_t)[keys count]);
    for (NSNumber *key in keys) {
        bookmarkAppend32(data, [key unsignedIntValue]);
        bookmarkAppend32(data, [[entries objectForKey:key] unsignedIntValue]);
        bookmarkAppend32(data, 0);
    }
    [data replaceBytesInRange:NSMakeRange(0, 4) withBytes:"book"];
    bookmarkStore32(data, 4, (uint32_t)[data length]);
    bookmarkStore32(data, 8, 0x10050000);
    bookmarkStore32(data, 12, 64);
    bookmarkStore32(data, 64, toc);
    return data;
}

static CFTypeRef bookmarkProperty(NSDictionary *items, NSString *key)
{
    id stored = [items objectForKey:key];
    if (stored) return CFRetain((CFTypeRef)stored);
    id value = nil;
    if ([key isEqual:NSURLNameKey]) value = bookmarkItem(items, 0x1020);
    else if ([key isEqual:NSURLCreationDateKey]) value = bookmarkItem(items, 0x1040);
    else if ([key isEqual:NSURLVolumeUUIDStringKey]) value = bookmarkItem(items, 0x2011);
    else if ([key isEqual:NSURLVolumeURLKey]) value = bookmarkItem(items, 0x2005);
    else {
        uint64_t bit = 0;
        if ([key isEqual:NSURLIsRegularFileKey]) bit = 1;
        else if ([key isEqual:NSURLIsDirectoryKey]) bit = 2;
        else if ([key isEqual:NSURLIsSymbolicLinkKey]) bit = 4;
        else if ([key isEqual:NSURLIsVolumeKey]) bit = 8;
        else if ([key isEqual:NSURLIsHiddenKey]) bit = 128;
        NSData *flags = bookmarkItem(items, 0x1010);
        if (bit && [flags isKindOfClass:[NSData class]] && [flags length] >= 16) {
            uint64_t actual, valid;
            memcpy(&actual, [flags bytes], 8);
            memcpy(&valid, (const char *)[flags bytes] + 8, 8);
            if (CFSwapInt64LittleToHost(valid) & bit) value = (id)((CFSwapInt64LittleToHost(actual) & bit) ? kCFBooleanTrue : kCFBooleanFalse);
        }
    }
    return value ? CFRetain((CFTypeRef)value) : NULL;
}

/* getattrlist attributes are packed on four-byte boundaries, including dates. */
static BOOL bookmarkObjectIdentity(NSString *path, uint64_t *fileID, struct timespec *birth)
{
    struct attrlist request = {0};
    request.bitmapcount = ATTR_BIT_MAP_COUNT;
    request.commonattr = ATTR_CMN_CRTIME | ATTR_CMN_FILEID;
    unsigned char buffer[4 + sizeof(struct timespec) + 8];
    if (getattrlist([path fileSystemRepresentation], &request, buffer, sizeof(buffer), FSOPT_NOFOLLOW) < 0) return NO;
    uint32_t length;
    memcpy(&length, buffer, 4);
    if (length != sizeof(buffer)) { errno = ENOTSUP; return NO; }
    memcpy(birth, buffer + 4, sizeof(*birth));
    memcpy(fileID, buffer + 4 + sizeof(*birth), 8);
    return YES;
}

static BOOL bookmarkFileID(NSString *path, uint64_t *fileID)
{
    struct attrlist request = {0};
    request.bitmapcount = ATTR_BIT_MAP_COUNT;
    request.commonattr = ATTR_CMN_FILEID;
    unsigned char buffer[12];
    if (getattrlist([path fileSystemRepresentation], &request, buffer, sizeof(buffer), FSOPT_NOFOLLOW) < 0) return NO;
    uint32_t length;
    memcpy(&length, buffer, 4);
    if (length != sizeof(buffer)) { errno = ENOTSUP; return NO; }
    memcpy(fileID, buffer + 4, 8);
    return YES;
}

static NSString *bookmarkVolumeUUID(NSString *path)
{
    struct attrlist request = {0};
    request.bitmapcount = ATTR_BIT_MAP_COUNT;
    request.volattr = ATTR_VOL_INFO | ATTR_VOL_UUID;
    struct { uint32_t length; uuid_t uuid; } result;
    if (getattrlist([path fileSystemRepresentation], &request, &result, sizeof(result), FSOPT_NOFOLLOW) < 0) return nil;
    uuid_t zero = {0};
    if (result.length != sizeof(result) || !memcmp(result.uuid, zero, sizeof(zero))) { errno = ENOTSUP; return nil; }
    uuid_string_t string;
    uuid_unparse_upper(result.uuid, string);
    return bookmarkUTF8(string, strlen(string));
}

static NSDate *bookmarkDate(struct timespec time)
{
    return [NSDate dateWithTimeIntervalSince1970:(NSTimeInterval)time.tv_sec + (NSTimeInterval)time.tv_nsec / 1000000000.0];
}
