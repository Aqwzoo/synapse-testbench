CXX = em++
CXXFLAGS = -std=c++20 -O3 -msimd128 -sWASM=1 -sMODULARIZE=1 -sEXPORT_ES6=1

all: wasm/synapse_engine.js

wasm/synapse_engine.js: cpp/engine.cpp cpp/engine.hpp
$(CXX) $(CXXFLAGS) cpp/engine.cpp -o wasm/synapse_engine.js
