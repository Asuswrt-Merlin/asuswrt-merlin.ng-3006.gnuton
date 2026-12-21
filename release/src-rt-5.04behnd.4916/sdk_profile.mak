# GPL 3.0.0.6.102.39407 (BCM6764 / RT-BE58U_V2 family) uses the
# WIFI7_SDK_20241007 ABI, including raw /dev/rtkswitch ioctl commands.
# The other models built from this shared 4916 tree use WIFI7_SDK_20231126.
ifneq (,$(filter 6764,$(CUR_CHIP_PROFILE)))
export ASUSWRT_BRCM_SDK_VERSION=WIFI7_SDK_20241007
else
export ASUSWRT_BRCM_SDK_VERSION=WIFI7_SDK_20231126
endif
