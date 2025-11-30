#ifndef LEGALIZER_HPP
#define LEGALIZER_HPP

#include "../database/database.hpp"

class Legalizer {
 public:
  Legalizer(Database& database);

  void Legalize();

 private:  
  void PreMmsim();
  void Mmsim();
  void PostMmsim();
  //add DDA constraint
  void PreDDA();

  void SpreadInstances();
  void AlignInstancesToNearestRow();
  void AlignInstancesToRows();
  void AlignInstancesToSites();
  void AllocateIllegalInstances();
  double CalculateVerticalDeadSpace(const InstanceId current_instance_id,
                                    RowId target_row_id, double candidate_x) ;
  void TransferCellType();
  void ResolveIllegalInstances();
  void ResolveEdgeSpacingConstraint();

  void SortInstancesByX();
  void SortInstancesByRowHeightByX();
  void UpdateInstanceEdgeType(InstanceId instance_id);
  void UpdateAllInstancesEdgeType();
  bool IsResultLegal();
  bool CheckEdgeTypeSpacing(InstanceId instance_id, double proposed_x, double proposed_y);
  bool CheckAndReportEdgeTypeViolations();
  void ClearInstanceSites(InstanceId instance_id);
  void FillInstanceSites(InstanceId instance_id);
  std::vector<InstanceId> FindAdjacentInstances(InstanceId instance_id,
                                                bool is_left,
                                                double adjacent_threshold);
  bool TryPlaceInstance(InstanceId root_instance_id, double root_instance_new_x,
                        double displacement_limit);

  Database& database_;
  std::vector<std::pair<double, InstanceId>> x_and_instance_id_sorted_by_x_;
  std::vector<std::vector<std::pair<double, InstanceId>>>
      x_and_instance_id_sorted_by_x_by_row_height_;
  std::vector<std::vector<InstanceId>> illegal_instance_ids_by_row_height_;

  // ==========================================
  // MGL 資料結構 (Nested Structs)
  // ==========================================
  // 1. LocalCell: MGL 運算用的輕量級 Instance
  struct LocalCell {
    InstanceId instance_id; // 對應回原始 Instance
    double x, y;            // 暫存的規劃位置
    double gp_x, gp_y;      // Global Placement 的原始位置 (計算 Displacement 用)
    double width;
    int row_height_num;     // 佔用幾個 Row (1, 2, 3...)
    
    bool is_fixed;          // 是否為固定障礙物 (不可推動)
    
    // Edge Type 資訊 (用於計算 Spacing)
    EdgeType left_edge_type;
    EdgeType right_edge_type;

    // 為了效能，可以快取該 Cell 與其他 EdgeType 的間距需求
    // 例如: spacing_requirements[target_edge_type]
    // 但初期先透過 Database 查詢即可
  };

  // 2. MGLInterval: 定義某個 Row 上的一個合法插入區間
  struct MGLInterval {
    int row_idx;       // 相對於 LocalRegion 的 Row Index (0 ~ region_height-1)
    
    double left_bound;  // 左邊界的極限 (由此區間左邊的 Cell 推擠極限決定)
    double right_bound; // 右邊界的極限
    
    // 指向定義這兩個邊界的 LocalCell (如果是邊界則為 nullptr)
    LocalCell* left_cell = nullptr;
    LocalCell* right_cell = nullptr;

    // 輔助函數：計算 Target Cell 放入此區間的 optimal x
    double GetOptimalX(double target_width, double target_gp_x) const;
  };

  // 3. LocalRegion: MGL 的運算視窗
  struct LocalRegion {
    double lx, hx;      // 視窗的左右邊界 (X軸)
    double ly, hy;      // 視窗的上下邊界 (Y軸)
    
    int bottom_row_id;  // 視窗對應的 Global Row ID (起始)
    int num_rows;       // 視窗包含多少個 Row

    // 視窗內所有的 Cells (包含 Target Cell 與鄰居)
    std::vector<LocalCell> cells;

    // 每個 Row 上有哪些 Cell (存 index 指向 cells vector)
    // rows[0] 代表 bottom_row_id 上的 cells
    std::vector<std::vector<int>> cells_on_rows; 

    void AddCell(const LocalCell& cell);
  };

  // ==========================================
  // MGL 核心函式宣告
  // ==========================================
  void AlignInstancesToSitesMGL(); // 主進入點
  LocalRegion DefineLocalRegion(InstanceId target_id, double search_width); // 收集視窗資料
  // 建立區間 (包含 PlaceL / PlaceR 的推擠邏輯) 回傳每個 Row 的可用區間列表
  std::vector<std::vector<MGLInterval>> ConstructIntervals(
      LocalRegion& region, const Instance& target_cell);

  // 推擠計算 (核心演算法)，計算在此 Region 內，如果加入 Target Cell，左邊的 Cell 最少要推到哪裡
  void CalculateLeftPush(LocalRegion& region, std::vector<double>& bounds_l);
  void CalculateRightPush(LocalRegion& region, std::vector<double>& bounds_r);

  // 尋找最佳位置 (Displacement Curve)
  double FindOptimalPositionMGL(
      const LocalRegion& region, 
      const std::vector<std::vector<MGLInterval>>& intervals, 
      const Instance& target_cell);

  // 寫回結果
  void CommitRegionPlacement(const LocalRegion& region);
  
};

#endif
