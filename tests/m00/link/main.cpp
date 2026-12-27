#include <boost/json.hpp>

int main()
{
    return boost::json::parse("42").as_int64() == 42 ? 0 : 1;
}
