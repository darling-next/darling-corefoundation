/* Included by NSURL.m after the record codec. */
static CFDataRef bookmarkCreate(CFAllocatorRef allocator, CFURLRef url, CFURLBookmarkCreationOptions options, CFArrayRef keys, CFURLRef relative, CFErrorRef *error)
{
    if (!url || CFGetTypeID(url) != CFURLGetTypeID()) { bookmarkError(error, 256); return NULL; }
    if ((options & (1UL << 11)) || (options & ~((1UL << 8) | (1UL << 9) | (1UL << 10) | (1UL << 12) | (1UL << 29)))) {
        bookmarkPOSIXError(error, ENOTSUP); return NULL;
    }
    NSURL *target = [(NSURL *)url absoluteURL];
    NSMutableDictionary *items = [NSMutableDictionary dictionary];
    if (options) bookmarkSet(items, 0xd010, bookmarkInteger(options));
    if (![target isFileURL]) {
        bookmarkSet(items, 0x1003, [[target absoluteURL] absoluteString]);
    } else {
        NSString *path = [[target path] stringByStandardizingPath];
        if (!path || [path lengthOfBytesUsingEncoding:NSUTF8StringEncoding] != strlen([path UTF8String])) {
            bookmarkError(error, 256); return NULL;
        }
        struct stat status;
        struct statfs volume;
        if (lstat([path fileSystemRepresentation], &status) < 0) {
            if (errno == ENOENT) bookmarkError(error, 260);
            else bookmarkPOSIXError(error, errno);
            return NULL;
        }
        NSString *volumePath = S_ISLNK(status.st_mode) ? [path stringByDeletingLastPathComponent] : path;
        if (statfs([volumePath fileSystemRepresentation], &volume) < 0) {
            if (errno == ENOENT) bookmarkError(error, 260);
            else bookmarkPOSIXError(error, errno);
            return NULL;
        }
        NSString *mount = [bookmarkUTF8(volume.f_mntonname, strlen(volume.f_mntonname)) stringByStandardizingPath];
        /* A host path leaked by statfs is not a usable guest volume root. */
        if (!mount || (![path isEqual:mount] && ![path hasPrefix:[mount isEqual:@"/"] ? @"/" : [mount stringByAppendingString:@"/"]])) {
            bookmarkPOSIXError(error, ENOTSUP); return NULL;
        }
        NSString *uuid = bookmarkVolumeUUID(mount);
        if (!uuid) { bookmarkPOSIXError(error, errno); return NULL; }
        uint64_t fileID, volumeID;
        struct timespec birth, volumeBirth;
        if (!bookmarkObjectIdentity(path, &fileID, &birth)) {
            bookmarkPOSIXError(error, errno); return NULL;
        }
        BOOL hasVolumeBirth = bookmarkObjectIdentity(mount, &volumeID, &volumeBirth);
        NSString *suffix = [path substringFromIndex:[mount isEqual:@"/"] ? 1 : [mount length]];
        if ([suffix hasPrefix:@"/"]) suffix = [suffix substringFromIndex:1];
        NSArray *components = [suffix length] ? [suffix componentsSeparatedByString:@"/"] : [NSArray array];
        NSMutableArray *identities = [NSMutableArray arrayWithCapacity:[components count]];
        NSString *current = mount;
        for (NSString *component in components) {
            current = [current stringByAppendingPathComponent:component];
            uint64_t componentID;
            if (!bookmarkFileID(current, &componentID)) {
                bookmarkPOSIXError(error, errno); return NULL;
            }
            [identities addObject:bookmarkInteger(componentID)];
        }
        /* Recheck the leaf after walking ancestors; do not serialize an
         * identity/path pair assembled across a concurrent replacement. */
        uint64_t checkedID;
        struct timespec checkedBirth;
        if (!bookmarkObjectIdentity(path, &checkedID, &checkedBirth)) { bookmarkPOSIXError(error, errno); return NULL; }
        if (checkedID != fileID || checkedBirth.tv_sec != birth.tv_sec || checkedBirth.tv_nsec != birth.tv_nsec ||
            ([identities count] && [[identities lastObject] unsignedLongLongValue] != fileID)) {
            bookmarkPOSIXError(error, EAGAIN); return NULL;
        }
        uint64_t flags = S_ISREG(status.st_mode) ? 1 : S_ISDIR(status.st_mode) ? 2 : S_ISLNK(status.st_mode) ? 4 : 0;
        if ([path isEqual:mount]) flags |= 8;
        uint64_t properties[3] = {CFSwapInt64HostToLittle(flags), CFSwapInt64HostToLittle(15), 0};
        bookmarkSet(items, 0x1004, components);
        bookmarkSet(items, 0x1005, identities);
        bookmarkSet(items, 0x1010, [NSData dataWithBytes:properties length:sizeof(properties)]);
        bookmarkSet(items, 0x1020, [path lastPathComponent]);
        bookmarkSet(items, 0x1030, bookmarkInteger(fileID));
        bookmarkSet(items, 0x1040, bookmarkDate(birth));
        if (relative) {
            NSURL *base = [(NSURL *)relative absoluteURL];
            if (![base isFileURL]) { bookmarkPOSIXError(error, ENOTSUP); return NULL; }
            NSArray *baseParts = [[[base path] stringByStandardizingPath] pathComponents];
            NSArray *targetParts = [path pathComponents];
            NSUInteger common = 0;
            while (common < [baseParts count] && common < [targetParts count] &&
                [[baseParts objectAtIndex:common] isEqual:[targetParts objectAtIndex:common]]) ++common;
            NSUInteger up = [baseParts count] - common, down = [targetParts count] - common;
            if (up) bookmarkSet(items, 0x1054, bookmarkInteger(up));
            if (down) bookmarkSet(items, 0x1055, bookmarkInteger(down));
            bookmarkSet(items, 0x1056, (id)kCFBooleanTrue);
        }
        bookmarkSet(items, 0x2002, mount);
        bookmarkSet(items, 0x2005, [NSURL fileURLWithPath:mount isDirectory:YES]);
        bookmarkSet(items, 0x2011, uuid);
        bookmarkSet(items, 0x2012, bookmarkInteger((uint64_t)volume.f_blocks * volume.f_bsize));
        if (hasVolumeBirth) bookmarkSet(items, 0x2013, bookmarkDate(volumeBirth));
        bookmarkSet(items, 0x2030, (id)([mount isEqual:@"/"] ? kCFBooleanTrue : kCFBooleanFalse));
        if (options & (1UL << 10)) bookmarkSet(items, 0xf017, [path lastPathComponent]);
        for (NSString *key in (NSArray *)keys) {
            if (!bookmarkIsString(key)) { bookmarkError(error, 256); return NULL; }
            CFTypeRef value = bookmarkProperty(items, key);
            if (value || (CFURLCopyResourcePropertyForKey(url, (CFStringRef)key, &value, NULL) && value)) {
                /* Do not capture unsupported Objective-C classes that cannot
                 * be represented as a native bookmark record. */
                if (bookmarkIsString((id)value) || [(id)value isKindOfClass:[NSData class]] ||
                    [(id)value isKindOfClass:[NSDate class]] || bookmarkIsNumber((id)value) ||
                    [(id)value isKindOfClass:[NSURL class]]) [items setObject:(id)value forKey:key];
                CFRelease(value);
            }
        }
    }
    NSData *encoded = bookmarkEncode(items);
    if (!encoded) { bookmarkError(error, 256); return NULL; }
    return CFDataCreate(allocator, [encoded bytes], [encoded length]);
}

static BOOL bookmarkMatches(NSString *path, uint64_t expectedID, NSDate *birth)
{
    uint64_t actualID;
    struct timespec actualBirth;
    if (!bookmarkObjectIdentity(path, &actualID, &actualBirth)) return NO;
    return actualID == expectedID && fabs([bookmarkDate(actualBirth) timeIntervalSinceDate:birth]) < 0.000001;
}

/* Keep the UUID-selected mount authority private to bookmark resolution.
 * Public fsgetpath's fsid alone cannot distinguish colliding Linux volumes.
 * Use libc directory streams (including its union-directory handling), never
 * raw getdirentries. Errors in unsearched branches remain incomplete searches,
 * not evidence that the object is absent. */
typedef struct {
    dev_t device;
    uint64_t fileID;
    NSDate *birth;
    NSString *uuid;
    size_t remaining;
    int incomplete;
} BookmarkSearch;

static void bookmarkSearchError(BookmarkSearch *search, int code)
{
    if (!search->incomplete) search->incomplete = code ? code : EIO;
}

/* Consumes fd. At most 64 ancestor streams and 100000 entries are visited.
 * A candidate is never accepted by inode alone, even when replacing the
 * original path reused its inode. */
static NSString *bookmarkSearchDirectory(int fd, NSString *path, BookmarkSearch *search, unsigned depth, BOOL descend)
{
    struct stat directory;
    if (fstat(fd, &directory) < 0) {
        int code = errno; close(fd); bookmarkSearchError(search, code); return nil;
    }
    if (directory.st_dev != search->device) { close(fd); return nil; }
    DIR *stream = fdopendir(fd);
    if (!stream) { int code = errno; close(fd); bookmarkSearchError(search, code); return nil; }
    NSString *found = nil;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(stream);
        if (!entry) {
            if (errno) bookmarkSearchError(search, errno);
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (!search->remaining) { bookmarkSearchError(search, EOVERFLOW); break; }
        --search->remaining;
        void *pool = objc_autoreleasePoolPush();
        NSString *name = bookmarkUTF8(entry->d_name, strlen(entry->d_name));
        NSString *candidate = name ? [path stringByAppendingPathComponent:name] : nil;
        struct stat status;
        if (!candidate) bookmarkSearchError(search, EILSEQ);
        else if (strlen([candidate fileSystemRepresentation]) >= PATH_MAX) bookmarkSearchError(search, ENAMETOOLONG);
        else if (fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW) < 0) {
            bookmarkSearchError(search, errno);
        } else if (status.st_dev == search->device) {
            uint64_t identity;
            if (!bookmarkFileID(candidate, &identity)) bookmarkSearchError(search, errno);
            else if (identity == search->fileID) {
                errno = 0;
                if (bookmarkMatches(candidate, search->fileID, search->birth)) {
                    NSString *candidateUUID = bookmarkVolumeUUID(candidate);
                    if (!candidateUUID) bookmarkSearchError(search, errno);
                    else if ([candidateUUID caseInsensitiveCompare:search->uuid] == NSOrderedSame) found = [candidate retain];
                } else if (errno) bookmarkSearchError(search, errno);
            }
            if (!found && descend && S_ISDIR(status.st_mode)) {
                if (depth >= 64) bookmarkSearchError(search, EOVERFLOW);
                else {
                    int child = openat(dirfd(stream), entry->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                    if (child < 0) bookmarkSearchError(search, errno);
                    else {
                        struct stat opened;
                        if (fstat(child, &opened) < 0) {
                            bookmarkSearchError(search, errno); close(child);
                        } else if (opened.st_dev != status.st_dev || opened.st_ino != status.st_ino) {
                            bookmarkSearchError(search, EAGAIN); close(child);
                        } else found = [bookmarkSearchDirectory(child, candidate, search, depth + 1, YES) retain];
                    }
                }
            }
        }
        objc_autoreleasePoolPop(pool);
        if (!found && !search->remaining) bookmarkSearchError(search, EOVERFLOW);
        if (found || !search->remaining) break;
    }
    if (closedir(stream) < 0) bookmarkSearchError(search, errno);
    return [found autorelease];
}

static NSString *bookmarkFindOnVolume(NSString *mount, NSArray *components, uint64_t fileID, NSDate *birth, NSString *uuid)
{
    int root = open([mount fileSystemRepresentation], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return nil;
    struct stat status;
    if (fstat(root, &status) < 0) { int code = errno; close(root); errno = code; return nil; }
    BookmarkSearch search = { status.st_dev, fileID, birth, uuid, 100000, 0 };
    /* The usual rename leaves its parent intact. Open each remembered
     * ancestor relative to the selected mount, without following symlinks. */
    int parent = openat(root, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    NSString *parentPath = mount;
    for (NSUInteger i = 0; parent >= 0 && i + 1 < [components count]; ++i) {
        NSString *component = [components objectAtIndex:i];
        int child = openat(parent, [component fileSystemRepresentation], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(parent);
        parent = child;
        if (parent >= 0) {
            struct stat ancestor;
            if (fstat(parent, &ancestor) < 0 || ancestor.st_dev != search.device) {
                close(parent); parent = -1;
            }
        }
        parentPath = [parentPath stringByAppendingPathComponent:component];
    }
    NSString *found = nil;
    if (parent >= 0) found = bookmarkSearchDirectory(parent, parentPath, &search, 0, NO);
    if (found) close(root);
    else found = bookmarkSearchDirectory(root, mount, &search, 0, YES);
    if (!found) errno = search.incomplete ? search.incomplete : ENOENT;
    return found;
}

static CFURLRef bookmarkResolve(CFAllocatorRef allocator, CFDataRef data, CFURLBookmarkResolutionOptions options, CFURLRef relative, CFArrayRef keys, Boolean *stale, CFErrorRef *error)
{
    if (stale) *stale = false;
    NSDictionary *items = bookmarkRead((NSData *)data);
    if (!items) { bookmarkError(error, 259); return NULL; }
    if (options & (1UL << 10)) { bookmarkError(error, 259); return NULL; }
    if (options & ~((1UL << 8) | (1UL << 9) | (1UL << 15))) { bookmarkPOSIXError(error, ENOTSUP); return NULL; }
    id directValue = bookmarkItem(items, 0x1003);
    NSURL *direct = bookmarkIsString(directValue) ? [NSURL URLWithString:directValue] : directValue;
    if ([direct isKindOfClass:[NSURL class]] && ![direct isFileURL] && [[direct scheme] length]) {
        return CFURLCreateWithString(allocator, (CFStringRef)[direct absoluteString], NULL);
    }
    NSArray *components = bookmarkItem(items, 0x1004), *ids = bookmarkItem(items, 0x1005);
    NSString *uuid = bookmarkItem(items, 0x2011);
    NSDate *birth = bookmarkItem(items, 0x1040);
    NSString *storedMount = bookmarkItem(items, 0x2002);
    if (![components isKindOfClass:[NSArray class]] || ![ids isKindOfClass:[NSArray class]] ||
        [components count] != [ids count] || !bookmarkIsString(uuid) ||
        ![birth isKindOfClass:[NSDate class]] || !bookmarkIsString(storedMount)) {
        bookmarkError(error, 259); return NULL;
    }
    for (id component in components) {
        if (!bookmarkIsString(component) || ![component length] || [component isEqual:@"."] || [component isEqual:@".."] || [component rangeOfString:@"/"].location != NSNotFound ||
            [component lengthOfBytesUsingEncoding:NSUTF8StringEncoding] != strlen([component UTF8String])) {
            bookmarkError(error, 259); return NULL;
        }
    }
    for (id identity in ids) if (!bookmarkIsNumber(identity)) { bookmarkError(error, 259); return NULL; }
    uint64_t fileID;
    if ([ids count]) fileID = [[ids lastObject] unsignedLongLongValue];
    else {
        NSNumber *rootID = bookmarkItem(items, 0x1030);
        if (!bookmarkIsNumber(rootID)) { bookmarkError(error, 259); return NULL; }
        fileID = [rootID unsignedLongLongValue];
    }
    struct statfs *mounts = NULL;
    int count = getmntinfo_r_np(&mounts, MNT_NOWAIT);
    if (count <= 0) { free(mounts); bookmarkPOSIXError(error, errno ? errno : ENODEV); return NULL; }
    NSString *mount = nil;
    /* UUID and the selected mount, not f_fsid, scope the fallback search. */
    /* Prefer the recorded mount, but never equate mount paths with identity. */
    for (int pass = 0; pass < 2 && !mount; ++pass) {
        for (int i = 0; i < count; ++i) {
            NSString *candidate = [bookmarkUTF8(mounts[i].f_mntonname, strlen(mounts[i].f_mntonname)) stringByStandardizingPath];
            if (!candidate || (pass == 0 && ![candidate isEqual:storedMount])) continue;
            NSString *candidateUUID = bookmarkVolumeUUID(candidate);
            if (candidateUUID && [candidateUUID caseInsensitiveCompare:uuid] == NSOrderedSame) {
                mount = candidate;
                break;
            }
        }
    }
    free(mounts);
    if (!mount) { bookmarkPOSIXError(error, ENODEV); return NULL; }
    NSString *path = mount;
    for (NSString *component in components) path = [path stringByAppendingPathComponent:component];
    BOOL moved = ![mount isEqual:storedMount];
    BOOL matched = bookmarkMatches(path, fileID, birth);
    id createdRelative = bookmarkItem(items, 0x1056);
    if (!matched && relative && bookmarkIsNumber(createdRelative) && [createdRelative boolValue] && [(NSURL *)relative isFileURL]) {
        id upValue = bookmarkItem(items, 0x1054), downValue = bookmarkItem(items, 0x1055);
        if ((upValue && !bookmarkIsNumber(upValue)) || (downValue && !bookmarkIsNumber(downValue))) {
            bookmarkError(error, 259); return NULL;
        }
        NSUInteger up = [upValue unsignedIntegerValue], down = [downValue unsignedIntegerValue];
        NSString *candidate = [[[(NSURL *)relative absoluteURL] path] stringByStandardizingPath];
        NSArray *targetParts = [path pathComponents];
        if (up < [[candidate pathComponents] count] && down < [targetParts count]) {
            NSString *relativePath = candidate;
            for (NSUInteger i = 0; i < up; ++i) relativePath = [relativePath stringByDeletingLastPathComponent];
            for (NSUInteger i = [targetParts count] - down; i < [targetParts count]; ++i) relativePath = [relativePath stringByAppendingPathComponent:[targetParts objectAtIndex:i]];
            if (bookmarkMatches(relativePath, fileID, birth) && [[bookmarkVolumeUUID(relativePath) uppercaseString] isEqual:[uuid uppercaseString]]) {
                path = relativePath;
                moved = YES;
                matched = YES;
            }
        }
    }
    if (!matched) {
        NSString *candidate = bookmarkFindOnVolume(mount, components, fileID, birth, uuid);
        if (!candidate) { bookmarkPOSIXError(error, errno); return NULL; }
        path = candidate;
        moved = YES;
    }
    /* Recheck every route before publishing a possibly replaced path. */
    errno = 0;
    if (!bookmarkMatches(path, fileID, birth)) { bookmarkPOSIXError(error, errno ? errno : ENOENT); return NULL; }
    NSString *resolvedUUID = bookmarkVolumeUUID(path);
    if (!resolvedUUID) { bookmarkPOSIXError(error, errno); return NULL; }
    if ([resolvedUUID caseInsensitiveCompare:uuid] != NSOrderedSame) { bookmarkPOSIXError(error, ENOENT); return NULL; }
    struct stat status;
    if (lstat([path fileSystemRepresentation], &status) < 0) { bookmarkPOSIXError(error, errno); return NULL; }
    CFURLRef result = CFURLCreateFromFileSystemRepresentation(allocator, (const UInt8 *)[path fileSystemRepresentation], strlen([path fileSystemRepresentation]), S_ISDIR(status.st_mode));
    if (!result) { bookmarkError(error, 256); return NULL; }
    if (stale) *stale = moved;
    /* Resolution resource keys request current resource caching, not mutation
     * of the stored bookmark. Reuse the existing CF resource cache interface. */
    for (NSString *key in (NSArray *)keys) {
        CFTypeRef value = NULL;
        if (CFURLCopyResourcePropertyForKey(result, (CFStringRef)key, &value, NULL) && value) {
            CFURLResourceInfoUpdateRelease(CFURLResourceInfo(result), (CFStringRef)key, value);
            CFRelease(value);
        }
    }
    return result;
}
