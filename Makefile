CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -pthread

all: traceroute

traceroute: traceroute.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<

clean:
	rm -f traceroute

.PHONY: all clean
