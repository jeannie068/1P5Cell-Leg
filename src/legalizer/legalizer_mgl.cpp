#include "legalizer.hpp"
#include "../util/const.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#include <iostream>
#include <map>
#include <set>

using namespace std;

// =========================================================
// LocalRegion Implementation
// =========================================================

void Legalizer::LocalRegion::AddCell(const LocalCell& cell) {
  cells.push_back(cell);
  int cell_idx = cells.size() - 1;

  // 將 Cell 註冊到它佔用的每一個 Local Row
  int start_local_row = static_cast<int>((cell.y - ly) / Site::height());

  for (int i = 0; i < cell.row_height_num; ++i) {
    int row_idx = start_local_row + i;
    if (row_idx >= 0 && row_idx < num_rows) {
      cells_on_rows[row_idx].push_back(cell_idx);
    }
  }
}

// =========================================================
// Legalizer MGL Main Logic
// =========================================================

void Legalizer::AlignInstancesToSitesMGL() {
  cout << "Align instances to sites (MGL)..." << endl;

  const double site_width = Site::width();
  const double row_height = Site::height();
  const double search_width = 50 * site_width; // Window 搜尋範圍

  SortInstancesByRowHeightByX();

  // 2. 逐一處理每個 Cell (Target Cell)
  // 策略：從高 Row Height (3-row) 的開始處理
  for (int h = x_and_instance_id_sorted_by_x_by_row_height_.size() - 1; h >= 0;
       --h) {
    auto& sorted_list = x_and_instance_id_sorted_by_x_by_row_height_[h];

    for (auto& pair : sorted_list) {
      InstanceId target_id = pair.second;
      Instance& target_cell = database_.instance(target_id);

      if (target_cell.is_fixed()) {
        continue;
      }

      // Step 2.1: 定義視窗 (Local Region)
      LocalRegion region = DefineLocalRegion(target_id, search_width);

      // Step 2.2 & 2.3: 構建區間並尋找最佳位置
      // 這裡簡化了 ConstructIntervals 的過程，直接在 FindOptimal 裡面呼叫推擠
      double best_x = FindOptimalPositionMGL(region, {}, target_cell);

      // Step 2.4: 更新位置
      if (best_x != numeric_limits<double>::max()) {
        // [FIX] 驗證目標位置是否真的空閒
        // MGL 只是計算理論上的可行空間，但鄰居並沒有被實際推移
        bool is_position_available = true;
        const int target_site_width = static_cast<int>(ceil(target_cell.width() / site_width));
        
        for (int k = 0; k < target_cell.num_sub_instances() && is_position_available; ++k) {
          double check_y = target_cell.position().y() + k * row_height;
          for (int s = 0; s < target_site_width && is_position_available; ++s) {
            double check_x = best_x + s * site_width;
            SiteId site_id = database_.site_id_by_position(Point(check_x, check_y));
            if (site_id == SiteId(UNDEFINED_ID)) {
              is_position_available = false;
            } else {
              const Site& site = database_.site(site_id);
              if (!site.is_valid() || site.has_sub_instance() ||
                  site.fence_region_id() != target_cell.fence_region_id()) {
                is_position_available = false;
              }
            }
          }
        }
        
        // [FIX] 額外檢查 EdgeType spacing
        if (is_position_available) {
          is_position_available = CheckEdgeTypeSpacing(target_id, best_x, target_cell.position().y());
        }
        
        if (is_position_available) {
          // 位置確實空閒，更新 Target Cell
          target_cell.set_position(Point(best_x, target_cell.position().y()));
          database_.UpdateInstanceSubInstancePositions(target_id);
          FillInstanceSites(target_id);
        } else {
          // 位置被佔用或違反 spacing，標記為 illegal
          illegal_instance_ids_by_row_height_
              .at(target_cell.num_sub_instances() - 1)
              .push_back(target_id);
        }
      } else {
        // 失敗處理：標記 Illegal，留給 AllocateIllegal 處理
        illegal_instance_ids_by_row_height_
            .at(target_cell.num_sub_instances() - 1)
            .push_back(target_id);
      }
    }
  }
  
  cout << "Illegal instances after MGL:" << endl;
  for (int i = 0; i < illegal_instance_ids_by_row_height_.size(); ++i) {
    cout << "  "
         << "# of " << i + 1
         << "-row-height: " << illegal_instance_ids_by_row_height_[i].size()
         << endl;
  }
}

Legalizer::LocalRegion Legalizer::DefineLocalRegion(InstanceId target_id,
                                                    double search_width) {
  LocalRegion region;
  
  // 透過 target_id 取得 Instance 參考
  const Instance& target_cell = database_.instance(target_id);

  const double site_width = Site::width();
  const double row_height = Site::height();
  const double die_min_x = database_.die_rect().min_corner().x();
  const double die_max_x = database_.die_rect().max_corner().x();
  const double die_min_y = database_.die_rect().min_corner().y();

  // 設定邊界
  region.lx = max(die_min_x, target_cell.position().x() - search_width);
  region.hx = min(die_max_x, target_cell.position().x() + target_cell.width() + search_width);
  
  // 設定 Y 軸範圍
  int target_bottom_row = static_cast<int>((target_cell.position().y() - die_min_y) / row_height);
  int target_top_row = target_bottom_row + target_cell.num_sub_instances() - 1;
  
  int region_bottom_row = max(0, target_bottom_row - 2);
  int region_top_row = min(database_.num_rows() - 1, target_top_row + 2);

  region.ly = die_min_y + region_bottom_row * row_height;
  region.hy = die_min_y + (region_top_row + 1) * row_height;
  region.bottom_row_id = region_bottom_row;
  region.num_rows = region_top_row - region_bottom_row + 1;
  
  region.cells_on_rows.resize(region.num_rows);

  std::set<InstanceId> found_instances;

  int start_site_x = static_cast<int>((region.lx - die_min_x) / site_width);
  int end_site_x = static_cast<int>((region.hx - die_min_x) / site_width);

  for (int r = region_bottom_row; r <= region_top_row; ++r) {
    double row_y = die_min_y + r * row_height;
    for (int sx = start_site_x; sx < end_site_x; ++sx) {
      double site_x = die_min_x + sx * site_width;
      SiteId site_id = database_.site_id_by_position(Point(site_x, row_y));
      if (site_id == SiteId(UNDEFINED_ID)) continue;
      
      const Site& site = database_.site(site_id);
      if (site.has_sub_instance()) {
        SubInstanceId sub_id = site.sub_instance_id();
        InstanceId inst_id = database_.sub_instance(sub_id).instance_id();
        
        // [修正]: 這裡現在比較的是 InstanceId，這才是正確的
        if (inst_id != target_id) {
            found_instances.insert(inst_id);
        }
      }
    }
  }

  for (InstanceId id : found_instances) {
    const Instance& inst = database_.instance(id);
    LocalCell l_cell;
    l_cell.instance_id = id;
    l_cell.x = inst.position().x();
    l_cell.y = inst.position().y();
    l_cell.gp_x = inst.global_placed_position().x();
    l_cell.gp_y = inst.global_placed_position().y();
    l_cell.width = inst.width();
    l_cell.row_height_num = inst.num_sub_instances();
    l_cell.is_fixed = inst.is_fixed();
    l_cell.left_edge_type = inst.left_edge_type();
    l_cell.right_edge_type = inst.right_edge_type();
    
    region.AddCell(l_cell);
  }

  for (auto& row_indices : region.cells_on_rows) {
    std::sort(row_indices.begin(), row_indices.end(), 
      [&](int a, int b) {
        return region.cells[a].x < region.cells[b].x;
      });
  }

  return region;
}

// =========================================================
// Push Logic (PlaceL / PlaceR)
// =========================================================

void Legalizer::CalculateLeftPush(LocalRegion& region, std::vector<double>& bounds_l) {
  // 初始化每個 Cell 的左邊界 (GP 位置 - 最大允許移動量，或者 Region 左邊界)
  // 這裡簡化：假設可以推到 Region 左邊界，但在 Cost Function 中懲罰大位移
  bounds_l.assign(region.cells.size(), region.lx);

  // 為了處理 Multi-row dependency，我們需要迭代直到收斂，或者依照 topological order
  // 由於我們已經依 X 排序，由左至右掃描每個 Row 即可處理大部分相依性
  
  // 使用一個陣列紀錄每個 Cell 目前計算出的最左 X
  // 初始化為 GP 位置 (如果要嚴格 MGL，可以設為 lx，但通常我們希望保留一定的順序)
  for(size_t i=0; i<region.cells.size(); ++i) {
      if (region.cells[i].is_fixed) {
          bounds_l[i] = region.cells[i].x; // Fixed cell 不動
      } else {
          // 這裡可以設定一個 max displacement limit
          bounds_l[i] = max(region.lx, region.cells[i].gp_x - 50 * Site::width());
      }
  }

  // 迭代每個 Row，將推擠效應向右傳遞
  for (int r = 0; r < region.num_rows; ++r) {
    const auto& row_indices = region.cells_on_rows[r];
    if (row_indices.empty()) continue;

    // 第一個 Cell 不需要被左邊的 Cell 推 (但受限於 boundary)
    
    // 從第二個 Cell 開始
    for (size_t k = 1; k < row_indices.size(); ++k) {
      int curr_idx = row_indices[k];
      int prev_idx = row_indices[k-1];
      
      LocalCell& curr = region.cells[curr_idx];
      LocalCell& prev = region.cells[prev_idx];

      // 計算 Spacing
      double spacing = database_.edge_type_spacing(prev.right_edge_type, curr.left_edge_type);
      
      // 推擠限制：curr 的左邊界必須 >= prev 的右邊界 + spacing
      double limit = bounds_l[prev_idx] + prev.width + spacing;
      
      if (bounds_l[curr_idx] < limit) {
        bounds_l[curr_idx] = limit;
        // 如果 curr 是 multi-row，這個更新需要同步到它佔用的其他 row 嗎？
        // 是的，但在簡單實作中，我們假設下一輪迴圈或其他 row 的處理會自然滿足 max 條件
        // 嚴謹做法：遞迴更新或多 pass 更新
      }
    }
  }
  
  // Multi-row Correction: 一個 Cell 在不同 Row 可能被推到不同位置，必須取最大值 (最靠右的限制)
  // 簡單做個 2-Pass 確保穩定
  for (int pass = 0; pass < 2; ++pass) {
      for (int r = 0; r < region.num_rows; ++r) {
        const auto& row_indices = region.cells_on_rows[r];
        for (size_t k = 1; k < row_indices.size(); ++k) {
            int curr_idx = row_indices[k];
            int prev_idx = row_indices[k-1];
            double spacing = database_.edge_type_spacing(region.cells[prev_idx].right_edge_type, region.cells[curr_idx].left_edge_type);
            bounds_l[curr_idx] = max(bounds_l[curr_idx], bounds_l[prev_idx] + region.cells[prev_idx].width + spacing);
        }
      }
  }
}

void Legalizer::CalculateRightPush(LocalRegion& region, std::vector<double>& bounds_r) {
  // 初始化為最右邊界
  bounds_r.assign(region.cells.size(), region.hx);
  
  for(size_t i=0; i<region.cells.size(); ++i) {
      if (region.cells[i].is_fixed) {
          bounds_r[i] = region.cells[i].x;
      } else {
          bounds_r[i] = min(region.hx, region.cells[i].gp_x + 50 * Site::width());
      }
  }

  // 由右至左掃描
  for (int r = 0; r < region.num_rows; ++r) {
    const auto& row_indices = region.cells_on_rows[r];
    if (row_indices.empty()) continue;

    for (int k = row_indices.size() - 2; k >= 0; --k) {
      int curr_idx = row_indices[k];
      int next_idx = row_indices[k+1]; // 右邊的 Cell
      
      LocalCell& curr = region.cells[curr_idx];
      LocalCell& next = region.cells[next_idx];

      double spacing = database_.edge_type_spacing(curr.right_edge_type, next.left_edge_type);
      
      // curr 的右邊界限制 (curr.x + w) <= next.x - spacing
      // curr.x <= next.x - spacing - curr.w
      double limit_x = bounds_r[next_idx] - spacing - curr.width;
      
      if (bounds_r[curr_idx] > limit_x) {
        bounds_r[curr_idx] = limit_x;
      }
    }
  }
  
  // Multi-row Correction (Min logic for right push)
  for (int pass = 0; pass < 2; ++pass) {
      for (int r = 0; r < region.num_rows; ++r) {
        const auto& row_indices = region.cells_on_rows[r];
        for (int k = row_indices.size() - 2; k >= 0; --k) {
            int curr_idx = row_indices[k];
            int next_idx = row_indices[k+1];
            double spacing = database_.edge_type_spacing(region.cells[curr_idx].right_edge_type, region.cells[next_idx].left_edge_type);
            bounds_r[curr_idx] = min(bounds_r[curr_idx], bounds_r[next_idx] - spacing - region.cells[curr_idx].width);
        }
      }
  }
}

// =========================================================
// Optimal Position Finder
// =========================================================

double Legalizer::FindOptimalPositionMGL(
    const LocalRegion& region, 
    const std::vector<std::vector<MGLInterval>>& intervals, 
    const Instance& target_cell) {

  // 為了簡單起見，我們不構建完整的 Intervals 結構，而是直接利用 CalculateLeftPush/RightPush
  // 來找出 Target Cell "能放的空間"
  
  // 1. 複製一份 Region 包含 Target Cell (假設 Target Cell 已經插入在某個相對位置)
  // 但 MGL 的精髓是嘗試不同的插入點。
  // 簡化策略：Target Cell 的 GP X 是主要參考點。
  // 我們計算：
  //   L_limit: Target Cell 左邊所有鄰居盡量往左推後，Target Cell 能放的最左位置
  //   R_limit: Target Cell 右邊所有鄰居盡量往右推後，Target Cell 能放的最右位置
  
  // 找出哪些 Cell 在 Target Cell 的左邊/右邊 (基於 GP 位置)
  LocalRegion temp_region = region; // Copy
  // 注意：temp_region 不包含 target_cell
  
  vector<double> bounds_l, bounds_r;
  CalculateLeftPush(temp_region, bounds_l);
  CalculateRightPush(temp_region, bounds_r);
  
  double target_gp_x = target_cell.global_placed_position().x();
  double target_y = target_cell.position().y();
  int target_start_row = static_cast<int>((target_y - region.ly) / Site::height());
  
  // 計算 Target Cell 在所有佔用 Row 上的可行範圍 Intersection
  double valid_min_x = region.lx;
  double valid_max_x = region.hx - target_cell.width();
  
  for (int i = 0; i < target_cell.num_sub_instances(); ++i) {
      int r = target_start_row + i;
      if (r < 0 || r >= region.num_rows) continue;
      
      const auto& row_indices = temp_region.cells_on_rows[r];
      
      // 在這個 Row 上，找到 Split Point (Target GP X 的插入點)
      // 找到最後一個 GP X < Target GP X 的 cell 為 Left Neighbor
      int left_neighbor_idx = -1;
      int right_neighbor_idx = -1;
      
      for(int idx : row_indices) {
          if (temp_region.cells[idx].gp_x < target_gp_x) {
              left_neighbor_idx = idx;
          } else {
              if (right_neighbor_idx == -1) right_neighbor_idx = idx;
          }
      }
      
      // 更新 valid_min_x (受限於 Left Neighbor)
      if (left_neighbor_idx != -1) {
          const LocalCell& lc = temp_region.cells[left_neighbor_idx];
          double spacing = database_.edge_type_spacing(lc.right_edge_type, target_cell.left_edge_type());
          // 使用 bounds_l[left_neighbor_idx] 代表它被推到極限的位置
          valid_min_x = max(valid_min_x, bounds_l[left_neighbor_idx] + lc.width + spacing);
      }
      
      // 更新 valid_max_x (受限於 Right Neighbor)
      if (right_neighbor_idx != -1) {
          const LocalCell& rc = temp_region.cells[right_neighbor_idx];
          double spacing = database_.edge_type_spacing(target_cell.right_edge_type(), rc.left_edge_type);
          // 使用 bounds_r[right_neighbor_idx] 代表它被推到極限的位置
          valid_max_x = min(valid_max_x, bounds_r[right_neighbor_idx] - spacing - target_cell.width());
      }
  }
  
  // 如果區間無效 (被夾死)
  if (valid_min_x > valid_max_x) {
      return numeric_limits<double>::max();
  }
  
  // 在 [valid_min_x, valid_max_x] 中尋找最佳位置
  // Cost = abs(x - gp_x)
  // 最佳解就是最接近 gp_x 的點
  double best_x = target_gp_x;
  if (best_x < valid_min_x) best_x = valid_min_x;
  if (best_x > valid_max_x) best_x = valid_max_x;
  
  // 最後檢查：Align to Site (Snap)
  // 這裡必須 Snap 到 Site Grid，並確保沒有違反 Spacing (因為 Snap 可能導致微小誤差)
  double site_w = Site::width();
  double snapped_x = round((best_x - database_.die_rect().min_corner().x()) / site_w) * site_w + database_.die_rect().min_corner().x();
  
  if (snapped_x < valid_min_x) snapped_x += site_w;
  if (snapped_x > valid_max_x) snapped_x -= site_w; // 可能導致 < valid_min_x，需再次檢查
  
  if (snapped_x < valid_min_x || snapped_x > valid_max_x) {
      return numeric_limits<double>::max(); // 無法 Snap 進去
  }
  
  return snapped_x;
}