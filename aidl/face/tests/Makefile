# Host-only build of the portable core + tests (no Android headers needed).
CXX ?= g++
CXXFLAGS = -std=c++20 -Wall -Wextra -Wno-unused-parameter -g -O1 -fsanitize=address,undefined
SRC = ../core/ArcEngine.cpp ../core/ArcSdk.cpp ../core/Nv21.cpp ../core/Policy.cpp ../core/Preview.cpp ../core/ReplayGuard.cpp ../core/TemplateStore.cpp core_test.cpp
core_test: $(SRC)
	$(CXX) $(CXXFLAGS) $(SRC) -o $@ -ldl
test: core_test
	./core_test
clean:
	rm -f session_harness session_harness_tsan
	rm -f core_test

# Real Session/Operation code against fake AIDL headers. FAKE_INC points at the
# stub headers (not part of the tree; they only mirror the V5 signatures used).
FAKE_INC ?= fake_aidl
HARNESS_SRC = ../Session.cpp ../PreviewRenderer.cpp ../Face.cpp ../core/ArcEngine.cpp ../core/ArcSdk.cpp ../core/Nv21.cpp ../core/Policy.cpp ../core/Preview.cpp ../core/ReplayGuard.cpp ../core/TemplateStore.cpp session_harness.cpp
session_harness: $(HARNESS_SRC) FakeSdk.h
	$(CXX) -std=c++20 -Wall -Wextra -Wno-unused-parameter -g -O1 -fsanitize=address,undefined -I$(FAKE_INC) -I.. $(HARNESS_SRC) -o $@ -ldl -lpthread
session_harness_tsan: $(HARNESS_SRC) FakeSdk.h
	$(CXX) -std=c++20 -Wall -Wextra -Wno-unused-parameter -g -O1 -fsanitize=thread -I$(FAKE_INC) -I.. $(HARNESS_SRC) -o $@ -ldl -lpthread
harness: session_harness
	./session_harness
harness_tsan: session_harness_tsan
	./session_harness_tsan
