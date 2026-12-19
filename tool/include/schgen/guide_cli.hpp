#pragma once
#include <optional>
#include <string>

namespace schgen {

std::string offline_guide_markdown();
std::optional<int> run_guide_command(int argc, char** argv);

}
