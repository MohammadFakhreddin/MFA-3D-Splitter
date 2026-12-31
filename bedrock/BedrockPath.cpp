#include "BedrockPath.hpp"

#include "BedrockAssert.hpp"
#include "BedrockCommon.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#endif

static bool LogCalledOnce = false;

//-------------------------------------------------------------------------------------------------

// The folder the program is in, or empty.
static std::filesystem::path ProgramFolder()
{
#if defined(_WIN32)
	wchar_t buffer[4096]{};
	auto const length = GetModuleFileNameW(nullptr, buffer, 4096);
	return length > 0 && length < 4096 ? std::filesystem::path(buffer).parent_path() : std::filesystem::path{};
#elif defined(__linux__)
	std::error_code error{};
	return std::filesystem::read_symlink("/proc/self/exe", error).parent_path();
#else
	return {};
#endif
}

//-------------------------------------------------------------------------------------------------

std::unique_ptr<mfa::Path> mfa::Path::Init()
{
    MFA_ASSERT(_instance == nullptr);
	return std::make_unique<mfa::Path>();
}

//-------------------------------------------------------------------------------------------------

mfa::Path::Path()
{
    _instance = this;
#if defined(ASSET_DIR)
	mAssetPath = std::filesystem::absolute(std::string(TO_LITERAL(ASSET_DIR))).string();
#endif

	// An installed copy has its assets next to the program.
	std::error_code error{};
	if (auto const installed = ProgramFolder() / "assets"; std::filesystem::is_directory(installed, error))
	{
		mAssetPath = installed.string();
	}

	static constexpr char const * OVERRIDE_ASSET_PATH = "./asset_dir.txt";
	if (std::filesystem::exists(OVERRIDE_ASSET_PATH))
	{
		std::ifstream nameFileout{};
		mAssetPath.clear();

		nameFileout.open(OVERRIDE_ASSET_PATH);
		while (nameFileout >> mAssetPath)
		{
			std::cout << mAssetPath;
		}
		nameFileout.close();
	    if (LogCalledOnce == false)
	    {
	        MFA_LOG_INFO("Override asset path is %s", mAssetPath.c_str());
	    }
	}
	else
	{
	    if (LogCalledOnce == false)
	    {
	        MFA_LOG_INFO("No override found, using the default directory: %s", mAssetPath.c_str());
	    }
	}

    LogCalledOnce = true;
}

//-------------------------------------------------------------------------------------------------

mfa::Path::~Path()
{
    MFA_ASSERT(_instance == this);
    _instance = nullptr;
};

//-------------------------------------------------------------------------------------------------

std::string mfa::Path::Get(std::string const & address)
{
	return Get(address.c_str());
}

//-------------------------------------------------------------------------------------------------

std::string mfa::Path::Get(char const * address)
{
    if (_instance == nullptr)
    {
        return "";
    }

    if (std::strncmp(address, "./", 2) == 0 ||
        std::strncmp(address, "/", 1) == 0 ||
        std::strncmp(address, "../", 3) == 0)

    {
        return address;
    }

    return std::filesystem::path(_instance->mAssetPath).append(address).string();
}

//-------------------------------------------------------------------------------------------------

std::string mfa::Path::Get(char const * address, char const * relativePath)
{
    if (std::strncmp(address, "./", 2) == 0 ||
        std::strncmp(address, "/", 1) == 0 ||
        std::strncmp(address, "../", 3) == 0)
    {
        return address;
    }
    return std::filesystem::path(relativePath).append(address).string();
}

//-------------------------------------------------------------------------------------------------

std::string mfa::Path::Relative(char const *address)
{
    if (_instance == nullptr)
    {
        return "";
    }
    if (std::strncmp(address, _instance->mAssetPath.c_str(), _instance->mAssetPath.size()) == 0)
    {
        return std::string(address).substr(_instance->mAssetPath.size());
    }
    return address;
}

//-------------------------------------------------------------------------------------------------

std::string mfa::Path::AssetPath()
{
    if (_instance == nullptr)
    {
        return "";
    }
    return _instance->mAssetPath;
}

//-------------------------------------------------------------------------------------------------
