.PHONY: clean
clean:
	rm -rf build lsp

build/test.uf2: main.c sdcard.c sdcard.h lsp/compile_commands.json
	cmake -B build -DCMAKE_SYSTEM_NAME=Generic -DCMAKE_C_COMPILER=/usr/sbin/arm-none-eabi-gcc -DCMAKE_CXX_COMPILER=/usr/sbin/arm-none-eabi-g++ -DCMAKE_ASM_COMPILER=/usr/sbin/arm-none-eabi-gcc -DPICO_SDK_PATH=/usr/share/pico-sdk -DPICO_PLATFORM=rp2040 && cmake --build build

lsp/compile_commands.json: CMakeLists.txt pico_sdk_import.cmake
	cmake -B lsp -DCMAKE_SYSTEM_NAME=Generic -DCMAKE_C_COMPILER=/usr/sbin/arm-none-eabi-gcc -DCMAKE_CXX_COMPILER=/usr/sbin/arm-none-eabi-g++ -DCMAKE_ASM_COMPILER=/usr/sbin/arm-none-eabi-gcc -DPICO_SDK_PATH=/usr/share/pico-sdk -DPICO_PLATFORM=rp2040 -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

flash: build/test.uf2
	cp build/*.uf2 /run/media/katzen/RPI-RP2/
