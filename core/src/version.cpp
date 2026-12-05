#include <audiostretch/version.hpp>

#include "version_config.hpp"

std::string_view audiostretch::version() noexcept
{
    return AUDIOSTRETCH_PROJECT_VERSION;
}
