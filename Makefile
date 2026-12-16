EMCC ?= emcc
SRC = cpp/engine.cpp
OUT_DIR = wasm
OUT_JS = $(OUT_DIR)/synapse_engine.js

CXXFLAGS = -std=c++20 -O3 -msimd128 -fno-exceptions -fno-rtti -Wall -Wextra

EXPORTED_FUNCS = '[\
	"_malloc",\
	"_free",\
	"_engine_init",\
	"_engine_set_lab",\
	"_engine_get_active_lab",\
	"_engine_step",\
	"_engine_reset",\
	"_engine_set_param",\
	"_engine_get_vertex_ptr",\
	"_engine_get_normal_ptr",\
	"_engine_get_uv_ptr",\
	"_engine_get_stress_ptr",\
	"_engine_get_index_ptr",\
	"_engine_get_vertex_count",\
	"_engine_get_index_count",\
	"_engine_get_bond_vertex_ptr",\
	"_engine_get_bond_stress_ptr",\
	"_engine_get_bond_vertex_count",\
	"_engine_get_topology_version",\
	"_engine_get_platen_y",\
	"_engine_get_telemetry",\
	"_engine_pointer_down",\
	"_engine_pointer_move",\
	"_engine_pointer_up",\
	"_engine_trigger_action"\
]'

LDFLAGS = \
	-s WASM=1 \
	-s ALLOW_MEMORY_GROWTH=1 \
	-s INITIAL_MEMORY=67108864 \
	-s MODULARIZE=1 \
	-s EXPORT_NAME="createSynapseEngine" \
	-s EXPORTED_FUNCTIONS=$(EXPORTED_FUNCS) \
	-s EXPORTED_RUNTIME_METHODS='["HEAPF32","HEAPU32","HEAP32"]' \
	-s ENVIRONMENT='web'

.PHONY: all clean serve

all: $(OUT_JS)

$(OUT_JS):$(SRC) cpp/engine.hpp
	@mkdir -p $(OUT_DIR)$(EMCC) $(CXXFLAGS)$(SRC) $(LDFLAGS) -o$(OUT_JS)

clean:
	rm -rf $(OUT_DIR)

serve: all
	python3 -m http.server 8080
