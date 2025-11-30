# AlignInstancesToRows Capacity-Aware 修改說明

## 概述

這個修改在 `AlignInstancesToRows` 階段加入了 **Row Capacity** 和 **EdgeType Spacing** 的考量，
目的是在決定 Y 軸（Row）時，就先預判「這行塞不塞得下」，避免後續 MMSIM 和 Tetris 階段因為
強制加入 spacing 導致大量 cells 被擠出合法區域或搬移很遠的距離。

## 主要修改內容

### 1. 新增 Row Usage Tracking 結構

```cpp
// 追蹤每行目前已使用的最右邊 X 座標
vector<double> row_rightmost_x(num_rows, die_min_x);

// 追蹤每行最後一個放置的 Instance ID
vector<InstanceId> last_instance_on_row(num_rows, InstanceId(UNDEFINED_ID));

// 追蹤每行最後一個 instance 的 right edge type（快取）
vector<EdgeType> last_right_edge_type_on_row(num_rows, EdgeType(0));
```

### 2. 計算 EdgeType Spacing 和 Capacity

對於每個候選 row，計算：

1. **max_required_spacing**: 當前 cell 與所有佔用行左鄰居之間所需的最大 spacing
2. **min_available_space**: 所有佔用行中最小的可用空間
3. **capacity_overflow**: 是否容量溢出（required_space > min_available_space）
4. **max_congestion_ratio**: 最大擁擠度（用於擁擠懲罰）

### 3. 修改 Cost Function

```cpp
const double cost = y_intrinsic_displacement + 
                    x_intrinsic_displacement + 
                    overlap_weight * overlap +
                    vertical_dead_space_weight * vertical_dead_space + 
                    horizontal_dead_space_weight * horizontal_dead_space +
                    capacity_cost +         // [新增] 容量溢出懲罰
                    spacing_cost +          // [新增] Spacing 成本
                    congestion_cost;        // [新增] 擁擠度懲罰
```

### 4. 更新 Row Usage Tracking

在 instance 放置後，更新追蹤結構：

```cpp
for (int k = 0; k < current_instance_row_height; ++k) {
    RowId r_id(best_row_id + k);
    if (new_rightmost_x > row_rightmost_x[r_id]) {
        row_rightmost_x[r_id] = new_rightmost_x;
        last_instance_on_row[r_id] = current_instance_id;
        last_right_edge_type_on_row[r_id] = current_right_edge_type;
    }
}
```

## 權重參數調整建議

| 參數 | 預設值 | 建議範圍 | 說明 |
|------|--------|----------|------|
| `capacity_penalty_weight` | 1e6 | 1e5 ~ 1e8 | 容量溢出的懲罰，應該設為很大的值以避免選擇塞不下的 row |
| `spacing_cost_weight` | 5.0 | 1.0 ~ 20.0 | EdgeType spacing 的成本權重，較高的值會傾向選擇 spacing 需求小的組合 |
| `congestion_penalty_weight` | 50.0 | 10.0 ~ 100.0 | 擁擠度懲罰權重，較高的值會避免選擇已經很滿的 row |

### 調參策略

1. **如果 HPWL 仍然很高**：
   - 降低 `spacing_cost_weight`，讓 displacement 權重相對提高
   - 降低 `congestion_penalty_weight`

2. **如果 illegal instances 仍然很多**：
   - 提高 `capacity_penalty_weight`
   - 提高 `congestion_penalty_weight`
   - 調整擁擠度閾值（目前是 0.7）

3. **如果執行速度太慢**：
   - 減少 row 搜索範圍
   - 簡化 spacing 計算（例如只檢查第一行的左鄰居）

## 整合步驟

### 方法 A：直接替換（推薦）

1. 備份原始的 `legalizer.cpp`
2. 將 `AlignInstancesToRows_CapacityAware.cpp` 中的函數複製到 `legalizer.cpp`，替換原有的 `AlignInstancesToRows()` 函數

### 方法 B：使用 str_replace 工具

使用以下步驟替換：

1. 找到原函數的開頭 `void Legalizer::AlignInstancesToRows() {`
2. 找到原函數的結尾（第 1076 行的 `}`）
3. 替換整個函數

## 注意事項

### 1. Multi-row Height Cells

對於 3-row height 的 HRE cell，每行可能有不同的左鄰居，因此需要取**所有佔用行中最大的 spacing 需求**：

```
Row 4: [Cell A]     [HRE Cell]  <- spacing with Cell A
Row 3: [Cell B]---[HRE Cell]    <- spacing with Cell B
Row 2: [Cell A]     [HRE Cell]  <- spacing with Cell A
```

### 2. Interval 邊界

修改版考慮了 interval 邊界，而不只是 die_width。這對於有 fence region 或 placement blockages 的設計很重要。

### 3. 貪婪演算法的局限性

由於是按 X 排序處理 instances，這是一種貪婪方法。可能存在以下局限：

- 先處理的 cell 可能佔據了較好的位置，導致後處理的 cell 被迫選擇較差的 row
- 無法全局優化

如果效果不佳，可以考慮：
- Two-pass 方法：第一遍估計擁擠度，第二遍調整權重
- 迭代優化：多次執行 AlignInstancesToRows

## 後續優化建議

1. **MMSIM 階段**：保持移除 `constraint_value += edge_spacing` 的狀態，讓 MMSIM 專注於 X 方向的優化

2. **AlignToSites 階段**：現有的 `CheckEdgeTypeSpacing` 邏輯應該仍然有效

3. **性能監控**：建議在 AlignInstancesToRows 後輸出統計信息：
   ```cpp
   // 統計每行的使用率
   for (int r = 0; r < num_rows; ++r) {
       double usage = (row_rightmost_x[r] - die_min_x) / die_width;
       if (usage > 0.9) {
           cout << "Warning: Row " << r << " usage: " << usage * 100 << "%" << endl;
       }
   }
   ```

## 預期效果

1. **減少 illegal instances**：因為在選 row 時就避免了容量溢出
2. **減少 Tetris 搬移距離**：cells 被分配到有足夠空間的 rows
3. **改善 HPWL**：減少大幅搬移帶來的 wirelength 增加
4. **EdgeType spacing violations 減少**：因為在分配時就考慮了 spacing

## 版本資訊

- 修改日期: 2024-11-26
- 基於: 原始 AlignInstancesToRows 函數
- 參考: Gemini Pro 3.0 設計方案 + 修正
