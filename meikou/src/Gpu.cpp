#include "Gpu.hpp"

#ifdef _WIN32
#include <windows.h>
#include <dxgi.h>
#endif

namespace meikou::gpu {

#ifdef _WIN32
namespace {
std::string Narrow(const wchar_t *w)
{
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
	return s;
}
} // namespace

std::vector<Adapter> List()
{
	std::vector<Adapter> out;
	IDXGIFactory1 *factory = nullptr;
	if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) || !factory)
		return out;
	IDXGIAdapter1 *adapter = nullptr;
	for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; i++) {
		DXGI_ADAPTER_DESC1 desc = {};
		if (SUCCEEDED(adapter->GetDesc1(&desc))) {
			Adapter a;
			a.index = i;
			a.name = Narrow(desc.Description);
			a.dedicated = desc.DedicatedVideoMemory;
			a.vendor = desc.VendorId;
			a.software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.VendorId == 0x1414; // Microsoft
			out.push_back(a);
		}
		adapter->Release();
	}
	factory->Release();
	return out;
}
#else
std::vector<Adapter> List()
{
	return {};
}
#endif

uint32_t Choose(int preferred, const std::vector<Adapter> &list, std::string &why)
{
	why.clear();
	if (list.empty()) {
		why = "系統預設";
		return 0;
	}
	if (preferred >= 0) {
		for (const Adapter &a : list)
			if ((int)a.index == preferred) {
				why = "使用者指定：" + a.name;
				return a.index;
			}
		why = "指定的顯示卡不在了，改用自動選擇；";
	}
	const Adapter *best = nullptr;
	for (const Adapter &a : list) {
		if (a.software)
			continue;
		if (!best || a.dedicated > best->dedicated)
			best = &a;
	}
	if (!best) {
		why += "只有軟體繪圖，使用第一張";
		return list.front().index;
	}
	why += "自動（獨立顯示卡優先）：" + best->name;
	return best->index;
}

} // namespace meikou::gpu
