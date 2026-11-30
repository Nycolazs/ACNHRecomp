// Which links of GitHub's answer about a release the launcher takes (desktop.cpp): the project's own repository,
// under its name today (Nycolazs/ACNHRecomp) or the one it will have (Nycolazs/ProjectDodo: GitHub's answer then
// names that one, whichever was asked for).
#pragma once

#include <initializer_list>
#include <string_view>

// Whether url is https://github.com/<one of the two>/<path>...: the exact prefix, with nothing in the rest that
// leads out of it ("..", or a % that may hide one).
inline bool is_project_url(std::string_view url, std::string_view path = "") {
    if (url.find("..") != std::string_view::npos || url.find('%') != std::string_view::npos) return false;
    for (std::string_view repo : {std::string_view("https://github.com/Nycolazs/ACNHRecomp/"),
                                  std::string_view("https://github.com/Nycolazs/ProjectDodo/")})
        if (url.substr(0, repo.size()) == repo && url.substr(repo.size(), path.size()) == path) return true;
    return false;
}
