Legalizer MGL Implementation Documentation
1. 專案背景與目標
本模組旨在改進 VLSI Standard Cell Legalizer 的 AlignInstancesToSites 階段。
原有的 Greedy 策略容易導致後進的 Cell 無法放置在理想位置。我們引入 Multi-row Global Legalization (MGL)，透過視窗化 (Window-based) 的推擠 (Shifting) 演算法，計算局部最佳解，以降低整體的 Displacement。

2. 參考依據

2.1 文獻
來源: "Pin-Accessible Legalization for Mixed-Cell-Height Circuits"
應用概念:
Displacement Curve: 評估移動 Cell 對整體位移成本的影響。
Window-based Optimization: 定義局部區域進行重排，而非全域重排。

2.2 參考原始碼 (Ripple Legalizer)
我們移植了 Ripple 的核心推擠邏輯，並針對 3-row HRE cells 與 Edge Type Spacing 進行了客製化改造。
| Ripple 檔案 | 參考函式 | 用途 | 本專案實作 |
| dp_datalocal.cpp | LocalCell, LocalRegion | 局部資料結構 | struct LocalCell, LocalRegion (於 legalizer.hpp) |
| dp_datalocal.cpp | placeL, placeR | 推擠計算 | CalculateLeftPush, CalculateRightPush |
| dp_movemll.cpp | isLegalMoveMLL | 主流程 | AlignInstancesToSitesMGL |

3. 實作細節 (legalizer_mgl.cpp)

3.1 資料結構
為了避免頻繁存取 Global Database 並支援模擬推擠，我們定義了輕量級結構：
LocalCell: 包含位置、尺寸、GP 座標、EdgeType、以及跨越的 Row 數。
LocalRegion: 包含視窗邊界、以及 cells_on_rows (記錄每個 Row 上有哪些 Cells，解決跨行相依性)。

3.2 核心演算法流程
排序: 依照 Row Height (大到小) 與 X 座標 排序 Instances。
定義視窗 (DefineLocalRegion):
以 Target Cell 為中心，左右擴展搜尋範圍。
掃描 Grid 找出範圍內的鄰居，轉換為 LocalCell。
推擠計算 (CalculateLeftPush/RightPush):
Edge Spacing: 應用 database_.edge_type_spacing(prev, curr) 計算必要的間距。
Multi-row Dependency: 對於跨越 3 個 Row 的 Cell，其位置受限於這 3 個 Row 上所有左鄰居的推擠極限 (取 Max)。
尋找最佳解 (FindOptimalPositionMGL):
利用左右推擠極限算出 valid_min_x 與 valid_max_x。
在此區間內找最接近 GP_X 的位置，並 Snap 到 Site Grid。

4. 如何維護與擴充
修改邏輯
所有 MGL 相關邏輯皆位於 legalizer_mgl.cpp。
若需修改 推擠規則 (如新增 Spacing Constraint)，請修改 CalculateLeftPush 與 CalculateRightPush。
若需修改 視窗大小，請調整 AlignInstancesToSitesMGL 中的 search_width。

5. 未來優化建議
Commit Mechanism: 目前僅更新 Target Cell，建議實作 CommitRegionPlacement 以同步更新被推擠鄰居的實際位置。
Cost Function: 可引入鄰居的 Displacement 作為 Cost 的一部分，而不僅僅是 Target Cell 的 Displacement。
Performance: 若 DefineLocalRegion 變慢，可優化 Database 的區域查詢 (Range Query) 效率。

# MGL 實現修復說明

## 問題根本原因

你遇到的斷言失敗：
```
Assertion failed: (!site.has_sub_instance()), function FillInstanceSites, file legalizer.cpp, line 2081
```

**根本原因**：MGL 的 `FindOptimalPositionMGL` 計算的是**理論上的可行空間**，假設鄰居可以被推移到極限位置。但在 `AlignInstancesToSitesMGL` 中：

1. 只更新了 target cell 的位置
2. **沒有實際移動鄰居 cells**
3. 鄰居的 sites 仍然被佔用
4. 當 `FillInstanceSites` 嘗試填充 target cell 的位置時，sites 可能仍被佔用

這與 Ripple 的實現方式不同。在 `dp_movemll.cpp` 的 `isLegalMoveMLL` 函數中，Ripple 會：
1. 計算最佳位置後，記錄所有需要被推擠的鄰居到 `m.legals` 列表
2. 在調用者處一起 commit 所有移動（包括 target 和鄰居）

---

## 修復方案

### 方案 1：快速修復 - 驗證位置是否真的空閒（已提供）

在 `FillInstanceSites` 之前，驗證目標位置的所有 sites 是否確實空閒。如果不空閒，標記為 illegal，交給 `AllocateIllegalInstances` 處理。

**優點**：
- 實現簡單
- 不會造成 assertion failure
- 與現有架構相容

**缺點**：
- 可能導致較多 illegal instances
- 沒有真正利用 MGL 的推擠能力

### 方案 2：完整 MGL 實現（推薦的未來改進）

實現完整的 MGL 流程，包括 commit 鄰居的新位置：

```cpp
void Legalizer::AlignInstancesToSitesMGL() {
  // ... 前面的代碼 ...

  for (auto& pair : sorted_list) {
    InstanceId target_id = pair.second;
    Instance& target_cell = database_.instance(target_id);

    if (target_cell.is_fixed()) continue;

    LocalRegion region = DefineLocalRegion(target_id, search_width);
    
    // 計算最佳位置和鄰居的新位置
    vector<pair<InstanceId, double>> neighbor_moves;
    double best_x = FindOptimalPositionMGLWithNeighborMoves(
        region, target_cell, neighbor_moves);

    if (best_x != numeric_limits<double>::max()) {
      // 1. 先清除所有需要移動的 cells 的 sites（包括鄰居）
      for (auto& [neighbor_id, new_x] : neighbor_moves) {
        ClearInstanceSites(neighbor_id);
      }
      
      // 2. 更新鄰居位置
      for (auto& [neighbor_id, new_x] : neighbor_moves) {
        Instance& neighbor = database_.instance(neighbor_id);
        neighbor.set_position(Point(new_x, neighbor.position().y()));
        database_.UpdateInstanceSubInstancePositions(neighbor_id);
      }
      
      // 3. 填充鄰居的新 sites
      for (auto& [neighbor_id, new_x] : neighbor_moves) {
        FillInstanceSites(neighbor_id);
      }
      
      // 4. 更新 target cell
      target_cell.set_position(Point(best_x, target_cell.position().y()));
      database_.UpdateInstanceSubInstancePositions(target_id);
      FillInstanceSites(target_id);
    } else {
      // 標記為 illegal
      illegal_instance_ids_by_row_height_
          .at(target_cell.num_sub_instances() - 1)
          .push_back(target_id);
    }
  }
}
```

**優點**：
- 真正利用 MGL 的推擠能力
- 更少的 illegal instances
- 更好的 displacement 結果

**缺點**：
- 實現複雜度較高
- 需要仔細處理鄰居移動的順序和依賴

---

## 使用說明

將 `legalizer_mgl_fixed.cpp` 的內容替換原有的 `legalizer_mgl.cpp`。

主要修改：
1. 在 `AlignInstancesToSitesMGL` 中加入了位置驗證邏輯（第 62-95 行）
2. 額外檢查 EdgeType spacing（第 87-89 行）
3. 如果位置被佔用或違反 spacing，標記為 illegal 而非直接填充

---

## 後續優化建議

1. **實現方案 2 的完整 MGL**：參考 Ripple 的 `placeSpreadL/R` 函數來實際推擠鄰居

2. **優化 DefineLocalRegion**：
   - 考慮 Fence Region 邊界
   - 動態調整視窗大小

3. **改進 FindOptimalPositionMGL**：
   - 實現完整的 Displacement Curve 計算（參考論文 Pin-Accessible Legalization）
   - 考慮鄰居的 displacement cost

4. **性能優化**：
   - 使用 Spatial Index（如 R-tree）加速鄰居查詢
   - 考慮多線程處理（參考 Ripple 的 thread-safe 實現）
