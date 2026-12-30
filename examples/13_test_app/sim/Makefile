CFLAGS = -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
OUT = ../../build/sim
SRC = ../src/main.c ../src/app.c ../src/net.c ../src/mqtt.c ../src/w5500.c ../src/text.c hal_sim.c

$(OUT)/gsafe_sim: $(SRC) $(wildcard ../src/*.h) $(OUT)/web_page.h $(OUT)/control_page.h
	gcc $(CFLAGS) -I../src -I$(OUT) $(SRC) -o $@
$(OUT)/web_page.h: ../web/index.html ../web/embed.py
	mkdir -p $(OUT)
	python3 ../web/embed.py $< $@
$(OUT)/control_page.h: control.html
	mkdir -p $(OUT)
	python3 -c "import json,sys; print('static const char control_page[] =\n' + '\n'.join(json.dumps(l, ensure_ascii=False) for l in open('control.html')) + ';')" > $@
