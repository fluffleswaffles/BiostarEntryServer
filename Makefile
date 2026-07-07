CXX = g++
CXXFLAGS = -std=c++20 -fdiagnostics-color=always
INCLUDES = -I./include -I./include/BSCommon -I/usr/local/include $(shell pkg-config --cflags libjpeg)
LDFLAGS = -L./lib -L/usr/local/lib64 -L/usr/local/lib $(shell pkg-config --libs-only-L libjpeg)
RPATH = -Wl,-rpath='$$ORIGIN/../bin' -Wl,-rpath=/usr/local/lib64
LIBS = -lBS_SDK_V2 -ldrogon -ltrantor -ljsoncpp -lssl -lcrypto -lpthread -ldl -lpqxx -lpq $(shell pkg-config --libs-only-l libjpeg)

TARGET = bin/BioEntryController
SOURCES = $(wildcard *.cpp)

RELEASE_FLAGS = -O2 -DNDEBUG
DEBUG_FLAGS = -g -O0 -DDEBUG -Wall -Wextra -Wpedantic

CXXFLAGS += $(RELEASE_FLAGS)

all: $(TARGET)

debug: CXXFLAGS += $(DEBUG_FLAGS)
debug: all

$(TARGET): $(SOURCES)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $^ -o $@ $(LDFLAGS) $(RPATH) $(LIBS)

clean:
	rm -f $(TARGET)

.PHONY: all clean debug