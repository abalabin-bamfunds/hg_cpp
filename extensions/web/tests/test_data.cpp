#include "test_data.hpp"

#include <filesystem>

namespace hg::web::test {

std::string test_data_file(std::string_view filename) {
    return (std::filesystem::path{HG_WEB_TEST_DATA_DIR} / filename).string();
}

}
