#include "lab.hpp"
#include "storage/migrations.hpp"

#include <boost/system/system_error.hpp>
#include <iostream>

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: db_migrate <migration-directory>\n";
        return 2;
    }
    try {
        auto report = relayim::storage::migrate(relayim::db_test::params(), argv[1]);
        std::cout << "already_applied=" << report.already_applied << " applied=" << report.applied << '\n';
        return 0;
    } catch (const boost::system::system_error& e) {
        std::cerr << "migration: " << e.what() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "migration: " << e.what() << '\n';
        return 1;
    }
}
