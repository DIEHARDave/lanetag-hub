# Native tests (Linux or WSL, g++):
#   make test   the core against simulated units, Bambu bus framing
#   make sim    the core between a host pty and serial devices (see sim.cpp)

SRC = ../../src
CXXFLAGS = -std=gnu++17 -Wall -Wextra -I $(SRC)
LIB = $(SRC)/mux.cpp

test: test.cpp bambu_test.cpp bmcu_test.cpp native_test.cpp cfs_test.cpp $(LIB) $(SRC)/bambu_bus.cpp $(SRC)/bmcu.cpp $(SRC)/native.cpp $(SRC)/cfs.cpp
	$(CXX) $(CXXFLAGS) test.cpp $(LIB) -o mux_test
	$(CXX) $(CXXFLAGS) bambu_test.cpp $(LIB) $(SRC)/bambu_bus.cpp -o bambu_test
	$(CXX) $(CXXFLAGS) bmcu_test.cpp $(LIB) $(SRC)/bambu_bus.cpp $(SRC)/bmcu.cpp -o bmcu_test
	$(CXX) $(CXXFLAGS) native_test.cpp $(LIB) $(SRC)/native.cpp -o native_test
	./mux_test
	./bambu_test
	./bmcu_test
	$(CXX) $(CXXFLAGS) cfs_test.cpp $(SRC)/cfs.cpp -o cfs_test
	./native_test
	./cfs_test

sim: sim.cpp $(LIB)
	$(CXX) $(CXXFLAGS) sim.cpp $(LIB) -o $@ -lutil

clean:
	rm -f test mux_test bambu_test bmcu_test native_test cfs_test sim

.PHONY: test clean
