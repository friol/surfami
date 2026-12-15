#ifndef STATESERIALIZER_H
#define STATESERIALIZER_H

/* save states - the same serialize() function of each component is used both to save and to load its state */

#include <vector>
#include <cstring>
#include <type_traits>

class stateSerializer
{
private:

	std::vector<unsigned char> buf;
	size_t pos = 0;
	bool error = false;

public:

	const bool loading;

	// saving
	stateSerializer() : loading(false) {}
	// loading from a buffer
	stateSerializer(const std::vector<unsigned char>& data) : buf(data), loading(true) {}

	void ioBytes(void* p, size_t n)
	{
		if (loading)
		{
			if (error || (pos + n > buf.size()))
			{
				error = true;
				return;
			}
			memcpy(p, &buf[pos], n);
			pos += n;
		}
		else
		{
			const unsigned char* src = (const unsigned char*)p;
			buf.insert(buf.end(), src, src + n);
		}
	}

	// plain values and plain structs (also arrays of them)
	template<typename T> void io(T& v)
	{
		static_assert(std::is_trivially_copyable<T>::value, "only plain data can be serialized");
		ioBytes(&v, sizeof(T));
	}

	std::vector<unsigned char>& getBuffer() { return buf; }
	bool hasError() { return error; }
	bool isAtEnd() { return pos == buf.size(); }
};

#endif
