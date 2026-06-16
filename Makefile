CXX = C:/msys64/ucrt64/bin/g++.exe
CXXFLAGS = -g -fdiagnostics-color=always
INCLUDES = -I./include -I./include/BSCommon
LDFLAGS = -L./lib -lbiostar
TARGET = main.exe
SOURCES = main.cpp

all: $(TARGET)

$(TARGET): $(SOURCES)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $^ -o $@ $(LDFLAGS)

clean:
	rm -f $(TARGET)

run: $(TARGET)
	./$(TARGET)

.PHONY: all clean run