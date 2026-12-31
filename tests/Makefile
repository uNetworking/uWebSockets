default:
	$(CXX) -std=c++17 -fsanitize=address Query.cpp -o Query
	./Query
	$(CXX) -std=c++17 -fsanitize=address ChunkedEncoding.cpp -o ChunkedEncoding
	./ChunkedEncoding
	$(CXX) -std=c++17 -fsanitize=address TopicTree.cpp -o TopicTree
	./TopicTree
	$(CXX) -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG -std=c++17 -g -fsanitize=address HttpRouter.cpp -o HttpRouter
	./HttpRouter
	$(CXX) -std=c++17 -fsanitize=address BloomFilter.cpp -o BloomFilter
	./BloomFilter
	$(CXX) -std=c++17 -fsanitize=address ExtensionsNegotiator.cpp -o ExtensionsNegotiator
	./ExtensionsNegotiator
	$(CXX) -std=c++17 -fsanitize=address HttpParser.cpp -o HttpParser
	./HttpParser
	$(CXX) -std=c++17 -fsanitize=address,undefined -I../uSockets/src WebSocketMaskingOverflow.cpp -o WebSocketMaskingOverflow
	./WebSocketMaskingOverflow
	$(CXX) -std=c++17 -fsanitize=address,undefined -I../uSockets/src WebSocketMaskingParity.cpp -o WebSocketMaskingParity
	./WebSocketMaskingParity
	$(MAKE) -C ../uSockets
	$(CXX) -std=c++17 -fsanitize=address -flto=auto -I../src -I../uSockets/src HttpResponse.cpp ../uSockets/*.o -lz -pthread -o HttpResponse
	UWS_HTTP_KEEP_ALIVE_TIMEOUT=1 ./HttpResponse
	$(CXX) -std=c++17 -fsanitize=address -flto=auto -I../src -I../uSockets/src WebSocketDropped.cpp ../uSockets/*.o -lz -pthread -o WebSocketDropped
	./WebSocketDropped
	$(CXX) -std=c++17 -fsanitize=address -flto=auto -I../src -I../uSockets/src WebSocketEndBackpressure.cpp ../uSockets/*.o -lz -pthread -o WebSocketEndBackpressure
	./WebSocketEndBackpressure

performance:
	$(CXX) -std=c++17 HttpRouter.cpp -O3 -o HttpRouter
	./HttpRouter

smoke:
	../Crc32 &
	sleep 1
	~/.deno/bin/deno run --allow-net smoke.mjs
	node smoke.mjs
	pkill Crc32

compliance:
	../EchoBody &
	sleep 1
	~/.deno/bin/deno run --allow-net fragment_test.ts --host localhost --port 3000
	~/.deno/bin/deno run --allow-net ../h1spec/http_test.ts localhost 3000
	pkill EchoBody
