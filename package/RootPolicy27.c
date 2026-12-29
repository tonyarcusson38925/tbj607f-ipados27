/*
 * The three root questions of the iPadOS 27 patches taken from UniXNU-apollo (patches/xnu-12377/apollo), answered by this
 * board's own verified storage path. native_verified_block_volume_device() (drivers/VirtioMmioBlock) returns a device only
 * when exactly one IOMedia carries the volume UUID and the UFS window below it passed the owner policy (signature and hash
 * table, native_ufs_block_authenticates). Nothing here grants anything on its own: no verified volume, no authorization.
 * UUIDs: profiles/os/ipados-27.0.1-24A446/profile.toml [root].
 */
typedef int t970_dev_t;
extern int native_verified_block_volume_device(const char *uuid, t970_dev_t *device, char *path, unsigned long size);
int native_sm8250_ufs_authenticates_root(t970_dev_t device);
int native_sm8250_ufs_authenticates_systemos(t970_dev_t device);
int native_sm8250_ufs_systemos_device(t970_dev_t *device, char *path, unsigned long size);

static const char os_uuid[] = "2F8E6EED-68D5-4261-B8A3-12571BAA2DD4";
static const char systemos_uuid[] = "F914C62A-AD00-47C6-8281-5746291C339A";

/* The answer is kept per volume once it was positive (the signature paths ask often); device 0 and NODEV are never cached. */
static int
t970_volume_is(const char *uuid, t970_dev_t device, t970_dev_t *known)
{
	if (device == 0 || device == -1) {
		return 0;
	}
	if (__atomic_load_n(known, __ATOMIC_ACQUIRE) == device) {
		return 1;
	}
	t970_dev_t found = -1;
	char path[64];
	if (!native_verified_block_volume_device(uuid, &found, path, sizeof(path)) || found != device) {
		return 0;
	}
	__atomic_store_n(known, device, __ATOMIC_RELEASE);
	return 1;
}

int
native_sm8250_ufs_authenticates_root(t970_dev_t device)
{
	static t970_dev_t known;
	return t970_volume_is(os_uuid, device, &known);
}

int
native_sm8250_ufs_authenticates_systemos(t970_dev_t device)
{
	static t970_dev_t known;
	return t970_volume_is(systemos_uuid, device, &known);
}

int
native_sm8250_ufs_systemos_device(t970_dev_t *device, char *path, unsigned long size)
{
	return native_verified_block_volume_device(systemos_uuid, device, path, size);
}
