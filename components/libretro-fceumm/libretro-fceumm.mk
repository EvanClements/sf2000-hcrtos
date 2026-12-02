# libretro-fceumm -- FCEUmm NES emulator, built as a static libretro core.

LIBRETRO_FCEUMM_INSTALL_STAGING = YES
LIBRETRO_FCEUMM_SUPPORT_SEPARATE_OUTPUT = YES
LIBRETRO_FCEUMM_DEPENDENCIES = kernel pthread

LIBRETRO_FCEUMM_MAKE_FLAGS = \
	TARGET_CROSS=$(TARGET_CROSS) \
	TARGET_CFLAGS="$(TARGET_CFLAGS)"

LIBRETRO_FCEUMM_CLEAN_CMDS = \
	$(TARGET_MAKE_ENV) $(LIBRETRO_FCEUMM_MAKE_ENV) $(MAKE) $(LIBRETRO_FCEUMM_MAKE_FLAGS) \
	-f $(@D)/Makefile.rtos -C $(@D) clean

LIBRETRO_FCEUMM_BUILD_CMDS = \
	rsync -au --chmod=u=rwX,go=rX --exclude .svn --exclude .git --exclude .hg --exclude .bzr --exclude CVS \
		$(TOPDIR)/components/libretro-fceumm/source/ $(@D)/ && \
	$(TARGET_MAKE_ENV) $(LIBRETRO_FCEUMM_MAKE_ENV) $(MAKE) $(LIBRETRO_FCEUMM_MAKE_FLAGS) \
		-f $(@D)/Makefile.rtos -C $(@D) all

LIBRETRO_FCEUMM_INSTALL_STAGING_CMDS = \
	$(TARGET_MAKE_ENV) $(LIBRETRO_FCEUMM_MAKE_ENV) $(MAKE) $(LIBRETRO_FCEUMM_MAKE_FLAGS) \
		-f $(@D)/Makefile.rtos -C $(@D) install

$(eval $(generic-package))
