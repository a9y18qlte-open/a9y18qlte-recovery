#!/system/bin/sh
BN=/dev/block/bootdevice/by-name
STATE=/dev/retrofit.state

layout() {
    /system/bin/lpmap -n $BN/system $BN >/dev/null 2>&1
    case $? in
        0) echo retrofit ;;
        2) echo static ;;
        *) echo error ;;
    esac
}

if [ "$1" = check ]; then
    old=$(cat $STATE 2>/dev/null)
    new=$(layout)
    if [ -n "$old" ] && [ "$new" != error ] && [ "$new" != "$old" ]; then
        echo "changed $old -> $new"
    else
        echo unchanged
    fi
    exit 0
fi

exec >/dev/retrofit.log 2>&1
i=0
while [ ! -e $BN/system ] && [ $i -lt 50 ]; do
    sleep 0.2
    i=$((i + 1))
done
setprop ro.boot.super_partition system
/system/bin/lpmap $BN/system $BN
rc=$?
echo "lpmap rc=$rc"
case $rc in
    0)
        cp /system/etc/twrp.fstab.dynamic /system/etc/twrp.fstab
        setprop ro.boot.dynamic_partitions true
        setprop ro.boot.dynamic_partitions_retrofit true
        setprop ro.boot.retrofit_dynamic 1
        echo retrofit > $STATE
        ;;
    2)
        setprop ro.boot.retrofit_dynamic 0
        echo static > $STATE
        ;;
    *)
        setprop ro.boot.retrofit_dynamic error
        ;;
esac
echo "<6>retrofit-setup: lpmap rc=$rc" > /dev/kmsg
