# out-of-tree build of mediatek's gpl vcu + vcodec decoder (from xiaomi emerald_r-u-oss, 5.10)
# ported to this 7.3 kernel: decoder only, vcu (vpud) path, mt6789 "v1" platform code
VC := mtk-vcodec
ccflags-y += -include $(src)/compat/jvc_compat.h -I$(src)/compat -I$(src)/include -I$(src)/mtk-vcu -I$(src)/$(VC) -I$(src)/$(VC)/vdec \
	-DCONFIG_VIDEO_MEDIATEK_VCU=1 -DCONFIG_VIDEO_MEDIATEK_VCODEC_V1=1 -Wno-error

obj-m += jelly-vcu.o jelly-vcodec-dec.o
jelly-vcu-y := mtk-vcu/mtk_vcu.o mtk-vcu/mtk_vcodec_mem.o compat/jvc_cmdq.o $(VC)/mtk_vcodec_util.o
jelly-vcodec-dec-y := $(VC)/mtk_vcodec_intr.o \
	$(VC)/mtk_vcodec_dec_drv.o $(VC)/vdec_drv_if.o $(VC)/mtk_vcodec_dec.o $(VC)/mtk_vcodec_dec_pm.o \
	$(VC)/vdec/vdec_common_if.o $(VC)/vdec/vdec_vcu_if.o \
	$(VC)/v1/mtk_vcodec_dec_pm_plat.o $(VC)/v1/vcodec_dvfs.o
