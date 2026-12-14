# Builds against the INSTALLED Hyprland headers, so the result matches the running
# compositor only until Hyprland is updated. plugin.sh rebuilds when it needs to.
CXX      ?= g++
CXXFLAGS ?= -O2
CXXFLAGS += -Wall -Wextra -Wno-unused-parameter
OUT      := agentdotool-ime-bypass.so

$(OUT): agentdotool-ime-bypass.cpp
	$(CXX) -shared -fPIC -std=c++26 $(CXXFLAGS) $(patsubst -I%,-isystem %,$(shell pkg-config --cflags hyprland pixman-1 libdrm)) -o $@ $<

clean:
	rm -f $(OUT)
.PHONY: clean
