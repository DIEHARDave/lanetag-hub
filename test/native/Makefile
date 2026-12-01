# Native tests of the multiplexer core (Linux or WSL, g++):
#   make test   the core against simulated units
#   make sim    the core between a host pty and serial devices (see sim.cpp)

SRC = ../../src
CXXFLAGS = -std=gnu++17 -Wall -Wextra -I $(SRC)
LIB = $(SRC)/mux.cpp

test: test.cpp $(LIB)
	$(CXX) $(CXXFLAGS) test.cpp $(LIB) -o $@
	./test

sim: sim.cpp $(LIB)
	$(CXX) $(CXXFLAGS) sim.cpp $(LIB) -o $@ -lutil

clean:
	rm -f test sim

.PHONY: test clean
