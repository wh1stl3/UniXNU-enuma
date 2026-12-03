extern "C" {
int native_verified_block_root_authorized(dev_t);
int native_verified_block_volume_device(const char *, dev_t *, char *, size_t);
int native_verified_block_manifest_sha384(dev_t, const char *, uint8_t[48]);
}

struct FakeVirtio : IOService {};
struct FakeUfs : IOService {
  const char *signed_uuid;
  bool online;
};

static int virtio_result, ufs_result, virtio_calls, ufs_calls;
static dev_t seen_device;
static const char *seen_uuid;

extern "C" int enuma_virtio_block_is_provider(IOService *provider)
{
  return dynamic_cast<FakeVirtio *>(provider) != nullptr;
}

extern "C" int native_ufs_block_authenticates(IOService *provider, const char *uuid, uint8_t *)
{
  auto *ufs = dynamic_cast<FakeUfs *>(provider);
  if (!ufs) return -1;
  return ufs->online && !strcmp(ufs->signed_uuid, uuid);
}

// INSERT_VIRTIO_FILTER

extern "C" int enuma_virtio_verified_block_root_authorized(dev_t device)
{
  ++virtio_calls;
  seen_device = device;
  return virtio_result;
}

extern "C" int enuma_ufs_verified_block_root_authorized(dev_t device)
{
  ++ufs_calls;
  seen_device = device;
  return ufs_result;
}

extern "C" int enuma_virtio_verified_block_volume_device(const char *uuid, dev_t *device, char *path, size_t size)
{
  ++virtio_calls;
  seen_uuid = uuid;
  if (virtio_result) { *device = 11; if (size) path[0] = 'V'; }
  return virtio_result;
}

extern "C" int enuma_ufs_verified_block_volume_device(const char *uuid, dev_t *device, char *path, size_t size)
{
  ++ufs_calls;
  seen_uuid = uuid;
  if (ufs_result) { *device = 22; if (size) path[0] = 'U'; }
  return ufs_result;
}

extern "C" int enuma_virtio_verified_block_manifest_sha384(dev_t device, const char *uuid, uint8_t digest[48])
{
  ++virtio_calls;
  seen_device = device;
  seen_uuid = uuid;
  if (virtio_result) memset(digest, 0x11, 48);
  return virtio_result;
}

extern "C" int enuma_ufs_verified_block_manifest_sha384(dev_t device, const char *uuid, uint8_t digest[48])
{
  ++ufs_calls;
  seen_device = device;
  seen_uuid = uuid;
  if (ufs_result) memset(digest, 0x22, 48);
  return ufs_result;
}

// INSERT_DISPATCH_IMPLEMENTATION

static IOService *media(const char *uuid, unsigned number, IOService *provider)
{
  auto *result = new IOService;
  result->parent = provider;
  result->setProperty("UUID", OSString::withCString(uuid));
  result->setProperty(kIOBSDMajorKey, OSNumber::withNumber(14, 32));
  result->setProperty(kIOBSDMinorKey, OSNumber::withNumber(number, 32));
  return result;
}

int main()
{
  const char uuid[] = "04769D26-2CA0-4825-B443-E2E5F88300F2";
  const char wrong[] = "14769D26-2CA0-4825-B443-E2E5F88300F2";
  FakeVirtio virtio;
  FakeUfs ufs;
  ufs.signed_uuid = uuid;
  ufs.online = true;
  IOService other;
  auto *m = media(uuid, 10, &other);
  const dev_t dev = makedev(14, 10);
  registry = {m};
  for (int kind = 0; kind != 3; ++kind) {
    m->parent = kind == 0 ? static_cast<IOService *>(&virtio) :
                kind == 1 ? static_cast<IOService *>(&ufs) : &other;
    virtio_result = ufs_result = 1;
    const int expected = kind != 2;
    virtio_calls = ufs_calls = 0;
    assert(native_verified_block_root_authorized(dev) == expected);
    assert(virtio_calls == (kind == 0) && ufs_calls == (kind == 1));
    if (expected) assert(seen_device == dev);
    virtio_calls = ufs_calls = 0;
    dev_t device = 0;
    char path[8] = {};
    assert(native_verified_block_volume_device(uuid, &device, path, sizeof(path)) == expected);
    assert(virtio_calls == (kind == 0) && ufs_calls == (kind == 1));
    if (expected) assert(seen_uuid == uuid && device == (kind == 0 ? 11 : 22));
    virtio_calls = ufs_calls = 0;
    uint8_t digest[48] = {};
    assert(native_verified_block_manifest_sha384(dev, uuid, digest) == expected);
    assert(virtio_calls == (kind == 0) && ufs_calls == (kind == 1));
    if (expected) assert(seen_device == dev && seen_uuid == uuid);
  }
  m->parent = &ufs;
  ufs.parent = &virtio;
  ufs_result = 0; virtio_result = 1;
  virtio_calls = ufs_calls = 0;
  assert(!native_verified_block_root_authorized(dev));
  assert(virtio_calls == 0 && ufs_calls == 1);
  ufs.parent = nullptr;
  m->parent = &virtio;
  virtio.parent = &ufs;
  ufs_result = 1; virtio_result = 0;
  virtio_calls = ufs_calls = 0;
  assert(!native_verified_block_root_authorized(dev));
  assert(virtio_calls == 1 && ufs_calls == 0);
  virtio.parent = nullptr;
  assert(enuma_ufs_provider_filter(&virtio, uuid, nullptr) == 0);
  assert(enuma_virtio_ufs_not_supported(&ufs, uuid, nullptr) == 0);
  assert(enuma_virtio_ufs_not_supported(&other, uuid, nullptr) == -1);
  m->parent = &ufs;
  virtio_calls = ufs_calls = 0;
  uint8_t digest[48];
  memset(digest, 0xa5, sizeof(digest));
  assert(!native_verified_block_manifest_sha384(dev, wrong, digest));
  assert(virtio_calls == 0 && ufs_calls == 0);
  for (uint8_t value : digest) assert(value == 0);
  m->setProperty("UUID", OSString::withCString(wrong));
  virtio_calls = ufs_calls = 0;
  ufs_result = 0;
  assert(!native_verified_block_manifest_sha384(dev, wrong, digest));
  assert(virtio_calls == 0 && ufs_calls == 1);
  m->setProperty("UUID", OSString::withCString(uuid));
  ufs_result = 1;
  registry = {m, media(uuid, 10, &ufs)};
  virtio_calls = ufs_calls = 0;
  assert(!native_verified_block_root_authorized(dev));
  dev_t selected = 0;
  char path[8] = "x";
  assert(!native_verified_block_volume_device(uuid, &selected, path, sizeof(path)));
  assert(selected == NODEV && path[0] == 0 && virtio_calls == 0 && ufs_calls == 0);
}
