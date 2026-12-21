# Makefile - Didotrio Grubu | İşletim Sistemleri 2026 Dönem Projesi
# Kullanım:
#   make              : projeyi derler (çalıştırılabilir dosya: ./didotrio)
#   make run-exp3     : Deney 3'ü çalıştırır (exp1 ... exp5)
#   make run-all      : 5 deneyin tamamını sırayla çalıştırır
#   make clean        : derleme çıktılarını siler

CC      ?= gcc
CFLAGS  := -std=c11 -Wall -Wextra -Wpedantic -O2 -g -D_GNU_SOURCE \
           -pthread -Isrc -Isrc/common
LDFLAGS := -pthread

TARGET  := didotrio
BUILD   := build

# src/ ve src/common/ altındaki tüm .c dosyaları otomatik bulunur
SRCS := $(wildcard src/*.c) $(wildcard src/common/*.c)
OBJS := $(SRCS:src/%.c=$(BUILD)/%.o)
DEPS := $(OBJS:.o=.d)

EXPS := run-exp1 run-exp2 run-exp3 run-exp4 run-exp5

.PHONY: all clean rebuild run-all help $(EXPS)

all: $(TARGET)

# Bağlama (link) adımı
$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

# Derleme adımı (-MMD: başlık bağımlılıklarını .d dosyasına yazar)
$(BUILD)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# Her deney: ./didotrio configs/expN.conf  (çıktı hem ekrana hem logs/ altına)
$(EXPS): run-%: all
	@mkdir -p logs
	./$(TARGET) configs/$*.conf | tee logs/$*.log

run-all: $(EXPS)

clean:
	rm -rf $(BUILD) $(TARGET)

rebuild: clean all

help:
	@echo "Hedefler: all, run-exp1..run-exp5, run-all, clean, rebuild"

-include $(DEPS)
