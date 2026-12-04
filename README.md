# Samsung Galaxy A9 (2018) SM-A920F device tree for OrangeFox Recovery Project

## Partition layouts

The recovery works with both layouts and picks one at boot.

- **Static:** `system`, `vendor` and `odm` are mounted from their own partitions.
- **Retrofit dynamic:** the GPT is untouched. The layout metadata sits at the start of `system` (geometry magic `gDla` at offset 4096), and logical `system`, `vendor` and `product` are dm-linear devices spread over the `system`, `vendor` and `odm` partitions.

`retrofit-setup.sh` runs from `init.recovery.qcom.rc` at `on fs` and calls `lpmap`, which checks the geometry and metadata checksums.

| `lpmap` result | Meaning | What the recovery does |
|---|---|---|
| 0 | retrofit layout mapped | creates `/dev/block/mapper/{system,vendor,product}`, installs `twrp.fstab.dynamic`, sets `ro.boot.retrofit_dynamic=1`, stops fastbootd writing raw `system`, `vendor` and `odm` |
| 2 | no layout metadata | keeps `twrp.fstab` (static) |
| 1 | metadata present but unusable | keeps `twrp.fstab`, sets `ro.boot.retrofit_dynamic=error`, blocks raw fastbootd writes |

In retrofit mode `/system_image`, `/vendor_image` and `/product_image` write to the logical devices, so a GSI or ROM image is never written over the metadata. An image larger than the logical partition is refused. The three physical partitions are available as `/super_system`, `/super_vendor` and `/super_odm` for flashing a retrofit image set (`lpmake --super-name system`, one image per block device).

`lpmap` is a prebuilt static arm64 binary in `recovery/root/system/bin`, built from `tools/lpmap.c` against the 12.1 static libc, so the OrangeFox tree does not have to build it. `lpmap [-n] <metadata-device> <by-name-dir>` prints the dm tables without mapping with `-n`, and `lpmap -u` removes the mappings.
