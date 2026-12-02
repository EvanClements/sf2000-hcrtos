# libretro-gambatte -- Gambatte GB/GBC emulator, built as a static libretro core.

LIBRETRO_GAMBATTE_INSTALL_STAGING = YES
LIBRETRO_GAMBATTE_SUPPORT_SEPARATE_OUTPUT = YES
LIBRETRO_GAMBATTE_DEPENDENCIES = kernel pthread

LIBRETRO_GAMBATTE_MAKE_FLAGS = \
	TARGET_CROSS=$(TARGET_CROSS) \
	TARGET_CFLAGS="$(TARGET_CFLAGS)"

LIBRETRO_GAMBATTE_CLEAN_CMDS = \
	$(TARGET_MAKE_ENV) $(LIBRETRO_GAMBATTE_MAKE_ENV) $(MAKE) $(LIBRETRO_GAMBATTE_MAKE_FLAGS) \
	-f $(@D)/Makefile.rtos -C $(@D) clean

LIBRETRO_GAMBATTE_BUILD_CMDS = \
	rsync -au --chmod=u=rwX,go=rX --exclude .svn --exclude .git --exclude .hg --exclude .bzr --exclude CVS \
		$(TOPDIR)/components/libretro-gambatte/source/ $(@D)/ && \
	$(TARGET_MAKE_ENV) $(LIBRETRO_GAMBATTE_MAKE_ENV) $(MAKE) $(LIBRETRO_GAMBATTE_MAKE_FLAGS) \
		-f $(@D)/Makefile.rtos -C $(@D) all

LIBRETRO_GAMBATTE_INSTALL_STAGING_CMDS = \
	$(TARGET_MAKE_ENV) $(LIBRETRO_GAMBATTE_MAKE_ENV) $(MAKE) $(LIBRETRO_GAMBATTE_MAKE_FLAGS) \
		-f $(@D)/Makefile.rtos -C $(@D) install

$(eval $(generic-package))
