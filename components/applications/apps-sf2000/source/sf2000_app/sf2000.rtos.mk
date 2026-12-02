CSRCS += $(shell find -L $(PROJECTOR_DIR)/ -name "*.c")
ASRCS += $(shell find -L $(PROJECTOR_DIR)/ -name "*.S")
CFLAGS += -I$(PROJECTOR_DIR)

