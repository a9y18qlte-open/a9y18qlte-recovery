#!/system/bin/sh
exec >/dev/retrofit.log 2>&1
BN=/dev/block/bootdevice/by-name
i=0
while [ ! -e $BN/system ] && [ $i -lt 50 ]; do
    sleep 0.2
    i=$((i + 1))
done
/system/bin/lpmap $BN/system $BN
rc=$?
echo "lpmap rc=$rc"
setprop ro.boot.super_partition system
case $rc in
    0)
        cp /system/etc/twrp.fstab.dynamic /system/etc/twrp.fstab
        setprop ro.boot.dynamic_partitions true
        setprop ro.boot.dynamic_partitions_retrofit true
        setprop ro.boot.retrofit_dynamic 1
        writable="boot,recovery,userdata,cache,vbmeta"
        for p in $(/system/bin/lpmap -n $BN/system $BN | grep -E '^(system|vendor|product|system_ext|odm)$'); do
            writable="$writable,$p"
        done
        setprop fastbootd.writable "$writable"
        ;;
    2)
        setprop ro.boot.retrofit_dynamic 0
        ;;
    *)
        setprop ro.boot.retrofit_dynamic error
        setprop fastbootd.writable boot,recovery,userdata,cache,vbmeta
        ;;
esac
echo "<6>retrofit-setup: lpmap rc=$rc" > /dev/kmsg
