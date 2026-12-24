CXX = g++
CXXFLAGS = -O2

app: main.o util.o
	$(CXX) -o $@ $^

main.o: main.cpp
	$(CXX) $(CXXFLAGS) -c $<

util.o: util.cpp
	$(CXX) $(CXXFLAGS) -c $<

clean:
	rm -f app *.o
