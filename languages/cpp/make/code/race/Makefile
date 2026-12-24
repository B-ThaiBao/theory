app: gen.h main.o
	g++ -o $@ main.o

gen.h:
	sleep 1
	echo "constexpr int answer = 42;" > gen.h

main.o: main.cpp
	g++ -c main.cpp

clean:
	rm -f app main.o gen.h
