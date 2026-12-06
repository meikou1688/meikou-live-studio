#pragma once
// 選擇畫面引擎用的顯示卡（Windows）。
// 筆電常有內顯（Intel UHD）＋獨立顯示卡（NVIDIA/AMD），系統預設的第一張常是內顯：效能較差，
// 舊的內顯驅動也有繪圖錯誤。自動模式選獨立顯示卡（專用記憶體最大、不是軟體繪圖的那張）。
#include <cstdint>
#include <string>
#include <vector>

namespace meikou::gpu {

struct Adapter {
	uint32_t index = 0;    // libobs 的 adapter 編號（DXGI EnumAdapters1 的順序）
	std::string name;      // 顯示卡名稱
	uint64_t dedicated = 0; // 專用顯示記憶體（位元組）
	uint32_t vendor = 0;   // PCI 廠商代碼：0x10DE NVIDIA、0x1002 AMD、0x8086 Intel
	bool software = false; // 軟體繪圖（Microsoft Basic Render Driver）
};

// 列出可用的顯示卡；不是 Windows 時回傳空的（Mac 只有一張，由系統決定）
std::vector<Adapter> List();

// preferred：使用者指定的編號，-1 表示自動。回傳要用的編號；why 填入說明（寫進紀錄檔）。
uint32_t Choose(int preferred, const std::vector<Adapter> &list, std::string &why);

} // namespace meikou::gpu
