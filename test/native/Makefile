# Native tests (Linux or WSL, g++):
#   make test   the core against simulated units, Bambu bus framing
#   make sim    the core between a host pty and serial devices (see sim.cpp)

SRC = ../../src
CXXFLAGS = -std=gnu++17 -Wall -Wextra -I $(SRC)
LIB = $(SRC)/mux.cpp

test: test.cpp bambu_test.cpp bmcu_test.cpp $(LIB) $(SRC)/bambu_bus.cpp $(SRC)/bmcu.cpp
	$(CXX) $(CXXFLAGS) test.cpp $(LIB) -o mux_test
	$(CXX) $(CXXFLAGS) bambu_test.cpp $(LIB) $(SRC)/bambu_bus.cpp -o bambu_test
	$(CXX) $(CXXFLAGS) bmcu_test.cpp $(LIB) $(SRC)/bambu_bus.cpp $(SRC)/bmcu.cpp -o bmcu_test
	./mux_test
	./bambu_test
	./bmcu_test

sim: sim.cpp $(LIB)
	$(CXX) $(CXXFLAGS) sim.cpp $(LIB) -o $@ -lutil

clean:
	rm -f test mux_test bambu_test bmcu_test sim

.PHONY: test clean
