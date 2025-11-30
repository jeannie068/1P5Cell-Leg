#include "legalizer.hpp"

#include "../util/const.hpp"
#include "sparse_matrix.hpp"
#include "vector.hpp"

#include <Eigen/SparseLU>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stack>

using namespace std;

using Triplet = Eigen::Triplet<double>;

// Public members

Legalizer::Legalizer(Database& database)
    : database_(database),
      x_and_instance_id_sorted_by_x_(),
      x_and_instance_id_sorted_by_x_by_row_height_(
          database_.max_instance_row_height(),
          vector<pair<double, InstanceId>>()),
      illegal_instance_ids_by_row_height_(database_.max_instance_row_height(),
                                          vector<InstanceId>()) {
  x_and_instance_id_sorted_by_x_.reserve(database_.num_instances());
}

void Legalizer::Legalize() {
  PreMmsim();
  Mmsim();
  PostMmsim();
  // PreDDA();
}

// Private members

void Legalizer::PreMmsim() {
  /* cout << "Spread instances..." << endl; */

  /* SpreadInstances(); */

	cout << "Align instances to rows..." << endl;
  AlignInstancesToRows();

	auto [total_displacement, site_displacement] = database_.ComputeTotalDisplacement();
  ofstream plot_al("plot_tmp/" + database_.design_name() + "/al.plt");
  database_.Plot(
      plot_al,
      "Align Result: Dis.(in site) = " + to_string(site_displacement));

	double total_vertical_dead_space = 0.0;
	for (int i = 0; i < database_.num_instances(); ++i) {
		const InstanceId instance_id(i);
		Instance& instance = database_.instance(instance_id);
		double vertical_dead_space = CalculateVerticalDeadSpace(
			instance_id,
			RowId(static_cast<int>((instance.position().y() - database_.die_rect().min_corner().y()) / Site::height())),
			instance.position().x());
		total_vertical_dead_space += vertical_dead_space;
	}
	cout << "==== Total vertical dead space after PreMMSIM: " << total_vertical_dead_space << endl;
}

void Legalizer::Mmsim() {
  cout << "MMSIM..." << endl;

  const int num_rows = database_.num_rows();
  const double site_width = Site::width();
  const int num_instances = database_.num_instances();
  const int num_sub_instances = database_.num_sub_instances();

  vector<Triplet> non_zero_elements;
  int row_idx = 0;
  int col_idx = 0;
  vector<double> v;
  int dummy_variable_idx = 0;

  // Helper lambda to get EdgeType spacing between two instances
  auto getEdgeTypeSpacing = [&](InstanceId prev_id, InstanceId curr_id) -> double {
    if (prev_id == InstanceId(UNDEFINED_ID) || curr_id == InstanceId(UNDEFINED_ID)) {
      return 0.0;
    }
    
    const Instance& prev_inst = database_.instance(prev_id);
    const Instance& curr_inst = database_.instance(curr_id);
    
    // Get the spacing from database
    return database_.edge_type_spacing(
        prev_inst.right_edge_type(), 
        curr_inst.left_edge_type()
    );
  };

  // Helper lambda to get instance ID from sub-instance ID
  auto getInstanceIdFromSubInstance = [&](SubInstanceId sub_id) -> InstanceId {
    if (sub_id >= num_sub_instances) {
      // This is a dummy variable
      return InstanceId(UNDEFINED_ID);
    }
    const SubInstance& sub_inst = database_.sub_instance(sub_id);
    return sub_inst.instance_id();
  };

  // Construct cell ordering constraint matrix with EdgeType spacing

  non_zero_elements.clear();
  row_idx = 0;
  col_idx = 0;
  dummy_variable_idx = 0;
  v.clear();

  vector<double> interval_end_sub_instance_xs;

  for (int i = 0; i < num_rows; ++i) {
    const RowId row_id(i);
    const Row& row = database_.row(row_id);

    SubInstanceId previous_sub_instance_id(UNDEFINED_ID);
    InstanceId previous_instance_id(UNDEFINED_ID);
    
    for (int j = 0; j < row.num_intervals(); ++j) {
      const IntervalId interval_id = row.interval_id(j);
      const Interval& interval = database_.interval(interval_id);

      for (int k = 0; k < interval.num_sub_instances(); ++k) {
        const SubInstanceId sub_instance_id = interval.sub_instance_id(k);
        const InstanceId current_instance_id = getInstanceIdFromSubInstance(sub_instance_id);

        if (previous_sub_instance_id != UNDEFINED_ID) {
          // Build constraint: current_x - previous_x >= previous_width + spacing
          col_idx = previous_sub_instance_id;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, -1));

          col_idx = sub_instance_id;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));

          ++row_idx;

          // Calculate the constraint value (width + potential EdgeType spacing)
          double constraint_value = 0.0;
          
          if (previous_sub_instance_id < num_sub_instances) {
            const SubInstance& previous_sub_instance =
                database_.sub_instance(previous_sub_instance_id);
            
            // Always add the width
            constraint_value = previous_sub_instance.width();
            
            // Add EdgeType spacing if this is a boundary between different instances
            if (previous_instance_id != UNDEFINED_ID && 
                current_instance_id != UNDEFINED_ID &&
                previous_instance_id != current_instance_id) {
              
              double edge_spacing = getEdgeTypeSpacing(previous_instance_id, current_instance_id);
              constraint_value += edge_spacing;
            }
          } else {
            // Previous is a dummy variable
            constraint_value = 0.0;
          }
          
          v.push_back(constraint_value);
        }

        previous_sub_instance_id = sub_instance_id;
        previous_instance_id = current_instance_id;
      }

      // Handle interval end (dummy variable)
      {
        const SubInstanceId sub_instance_id(num_sub_instances + dummy_variable_idx);

        interval_end_sub_instance_xs.push_back(interval.end());

        ++dummy_variable_idx;

        if (previous_sub_instance_id != UNDEFINED_ID) {
          col_idx = previous_sub_instance_id;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, -1));

          col_idx = sub_instance_id;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));

          ++row_idx;

          // Calculate constraint value for dummy variable transition
          double constraint_value = 0.0;
          
          if (previous_sub_instance_id < num_sub_instances) {
            const SubInstance& previous_sub_instance =
                database_.sub_instance(previous_sub_instance_id);
            
            // Only add width, no EdgeType spacing for dummy variables
            constraint_value = previous_sub_instance.width();
          } else {
            // Previous is also a dummy variable
            constraint_value = 0.0;
          }
          
          v.push_back(constraint_value);
        }

        previous_sub_instance_id = sub_instance_id;
        previous_instance_id = InstanceId(UNDEFINED_ID);  // Dummy variable has no instance
      }
    }
  }

  const int num_interval_end_sub_instances = dummy_variable_idx;

  SparseMatrix cell_ordering_constraint_matrix(
      row_idx, num_sub_instances + num_interval_end_sub_instances);
  cell_ordering_constraint_matrix.setFromTriplets(non_zero_elements.begin(),
                                                  non_zero_elements.end());

  Vector width_vector(Eigen::Map<Vector>(v.data(), v.size()));

  // Construct interval constraint matrix.

  non_zero_elements.clear();
  row_idx = 0;
  col_idx = 0;
  v.clear();

  for (int i = 0; i < num_rows; ++i) {
    const RowId row_id(i);
    const Row& row = database_.row(row_id);

    for (int j = 0; j < row.num_intervals(); ++j) {
      const IntervalId interval_id = row.interval_id(j);
      const Interval& interval = database_.interval(interval_id);

      if (interval.num_sub_instances() > 0) {
        const SubInstanceId sub_instance_id = interval.first_sub_instance_id();

        col_idx = sub_instance_id;
        non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));

        v.push_back(interval.begin());

        ++row_idx;
      }
    }
  }

  SparseMatrix interval_begin_constraint_matrix(
      row_idx, num_sub_instances + num_interval_end_sub_instances);
  interval_begin_constraint_matrix.setFromTriplets(non_zero_elements.begin(),
                                                   non_zero_elements.end());

  Vector interval_begin_vector(Eigen::Map<Vector>(v.data(), v.size()));

  SparseMatrix interval_constraint_matrix = interval_begin_constraint_matrix;
  Vector interval_vector = interval_begin_vector;

  // Construct multi-row-height instance constraint matrix.

  non_zero_elements.clear();
  row_idx = 0;
  col_idx = 0;
  dummy_variable_idx = 0;

  for (int i = 0; i < num_instances; ++i) {
    const InstanceId instance_id(i);
    const Instance& instance = database_.instance(instance_id);

    if (instance.is_fixed()) {
      continue;
    }

    for (int j = 1; j < instance.num_sub_instances(); ++j) {
      const SubInstanceId lower_sub_instance_id =
          instance.sub_instance_id(j - 1);
      const SubInstanceId sub_instance_id = instance.sub_instance_id(j);

      col_idx = lower_sub_instance_id;
      non_zero_elements.push_back(Triplet(row_idx, col_idx, -1));

      col_idx = sub_instance_id;
      non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));

      if (instance.num_sub_instances() > 2) {
        if (j == 1) {
          col_idx = num_sub_instances + num_interval_end_sub_instances +
                    dummy_variable_idx;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));
        } else if (j == instance.num_sub_instances() - 1) {
          col_idx = num_sub_instances + num_interval_end_sub_instances +
                    dummy_variable_idx;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));

          ++dummy_variable_idx;
        } else {
          col_idx = num_sub_instances + num_interval_end_sub_instances +
                    dummy_variable_idx;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));

          ++dummy_variable_idx;

          col_idx = num_sub_instances + num_interval_end_sub_instances +
                    dummy_variable_idx;
          non_zero_elements.push_back(Triplet(row_idx, col_idx, 1));
        }
      }

      ++row_idx;
    }
  }

  SparseMatrix multi_row_height_instance_constraint_matrix(
      row_idx,
      num_sub_instances + num_interval_end_sub_instances + dummy_variable_idx);
  multi_row_height_instance_constraint_matrix.setFromTriplets(
      non_zero_elements.begin(), non_zero_elements.end());

  // Combine constraint matrices and make sure the result is of full row rank.

  const int num_dummy_variables =
      max(interval_constraint_matrix.rows(),
          multi_row_height_instance_constraint_matrix.cols() -
              num_sub_instances - num_interval_end_sub_instances);
  const int num_variables =
      num_sub_instances + num_interval_end_sub_instances + num_dummy_variables;

  SparseMatrix constraint_matrix = ConcatenateMatricesVertically(
      ConcatenateMatricesHorizontally(
          cell_ordering_constraint_matrix,
          SparseMatrix(cell_ordering_constraint_matrix.rows(),
                       num_dummy_variables)),
      ConcatenateMatricesHorizontally(
          interval_constraint_matrix,
          num_dummy_variables > interval_constraint_matrix.rows()
              ? ConcatenateMatricesHorizontally(
                    -1 * MakeIdentityMatrix(interval_constraint_matrix.rows()),
                    SparseMatrix(interval_constraint_matrix.rows(),
                                 num_dummy_variables -
                                     interval_constraint_matrix.rows()))
              : -1 * MakeIdentityMatrix(interval_constraint_matrix.rows())));

  Vector multiplier_vector(width_vector.rows() + interval_vector.rows());
  multiplier_vector << width_vector, interval_vector;

  if (num_variables > multi_row_height_instance_constraint_matrix.cols()) {
    multi_row_height_instance_constraint_matrix =
        ConcatenateMatricesHorizontally(
            multi_row_height_instance_constraint_matrix,
            SparseMatrix(
                multi_row_height_instance_constraint_matrix.rows(),
                num_variables -
                    multi_row_height_instance_constraint_matrix.cols()));
  }

  // Construct global placed position vector.

  const double interval_end_sub_instance_penalty_weight = 1.0e9;  // TODO: Tune.

  v = vector<double>(num_variables, 0.0);

  for (int i = 0; i < num_sub_instances; ++i) {
    const SubInstanceId sub_instance_id(i);
    const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

    v[i] = -1 * sub_instance.position().x();
  }
  for (int i = 0; i < num_interval_end_sub_instances; ++i) {
    v[num_sub_instances + i] = -1 * interval_end_sub_instance_penalty_weight *
                               interval_end_sub_instance_xs[i];
  }

  Vector global_placed_position_vector(Eigen::Map<Vector>(v.data(), v.size()));

  // Rest of the function remains the same...
  // [Continue with the remaining LCP solver code as in original]

  // Prepare matrices.

  const SparseMatrix Q = ConcatenateMatricesVertically(
      ConcatenateMatricesHorizontally(
          ConcatenateMatricesVertically(
              ConcatenateMatricesHorizontally(
                  MakeIdentityMatrix(num_sub_instances),
                  SparseMatrix(num_sub_instances,
                               num_interval_end_sub_instances)),
              ConcatenateMatricesHorizontally(
                  SparseMatrix(num_interval_end_sub_instances,
                               num_sub_instances),
                  interval_end_sub_instance_penalty_weight *
                      MakeIdentityMatrix(num_interval_end_sub_instances))),
          SparseMatrix(num_sub_instances + num_interval_end_sub_instances,
                       num_dummy_variables)),
      ConcatenateMatricesHorizontally(
          SparseMatrix(num_dummy_variables,
                       num_sub_instances + num_interval_end_sub_instances),
          MakeIdentityMatrix(num_dummy_variables)));
  const SparseMatrix E = multi_row_height_instance_constraint_matrix;
  const SparseMatrix B = constraint_matrix;
  const Vector p = global_placed_position_vector;
  const Vector b = multiplier_vector;

  const SparseMatrix E_T = E.transpose();
  const SparseMatrix B_T = B.transpose();

  const double lambda = 1000;

  const SparseMatrix F = Q + lambda * E_T * E;

  const SparseMatrix A = ConcatenateMatricesVertically(
      ConcatenateMatricesHorizontally(F, -1 * B_T),
      ConcatenateMatricesHorizontally(B, SparseMatrix(B.rows(), B.rows())));
  const Vector q = [&]() {
    Vector tmp(p.rows() + b.rows());
    tmp << p, -1 * b;
    return tmp;
  }();

  const SparseMatrix D = TridiagMatrix(
      (B * B_T) -
      (B *
       (lambda * E_T *
        InverseDiagonalMatrix(MakeIdentityMatrix(E.rows()) + lambda * E * E_T) *
        E) *
       B_T));

  const double beta = 0.5;
  const double theta = 0.5;

  const SparseMatrix M = ConcatenateMatricesVertically(
      ConcatenateMatricesHorizontally((1 / beta) * F,
                                      SparseMatrix(B.cols(), B.rows())),
      ConcatenateMatricesHorizontally(B, (1 / theta) * D));
  const SparseMatrix N = ConcatenateMatricesVertically(
      ConcatenateMatricesHorizontally((1 / beta - 1) * F, B_T),
      ConcatenateMatricesHorizontally(SparseMatrix(B.rows(), B.cols()),
                                      (1 / theta) * D));
  const SparseMatrix I = MakeIdentityMatrix(M.rows());

  const double gamma = 10;
  const double epsilon = site_width / 4;  // TODO: Tune.

  v = vector<double>(q.rows(), epsilon);

  const Vector e(Eigen::Map<Vector>(v.data(), v.size()));

  // Start main algorithm.

  v = vector<double>(q.rows(), 0.0);

  Vector s(Eigen::Map<Vector>(v.data(), v.size()));

  v = vector<double>(q.rows(), 0.0);

  for (int i = 0; i < num_sub_instances; ++i) {
    const SubInstanceId sub_instance_id(i);
    const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

    v[i] = sub_instance.position().x();
  }
  for (int i = 0; i < num_interval_end_sub_instances; ++i) {
    v[num_sub_instances + i] = interval_end_sub_instance_xs[i];
  }

  Vector z(Eigen::Map<Vector>(v.data(), v.size()));

  Vector previous_z(z);
  Vector z_sub_instance_diff_abs;
  int k = 0;
  Eigen::SparseLU<SparseMatrix> lu_solver;
  const SparseMatrix M_plus_I = M + I;
  const SparseMatrix I_minus_A = I - A;
  const Vector gamma_multiply_q = gamma * q;
  lu_solver.compute(M_plus_I);
  
  cout << "Start MMSIM Solver..." << endl;
  do {
    s = lu_solver.solve(N * s + I_minus_A * AbsVector(s) - gamma_multiply_q);

    previous_z = z;
    z = (1 / gamma) * (AbsVector(s) + s);

    Vector z_sub_instance = z.head(num_sub_instances);
    Vector previous_z_sub_instance = previous_z.head(num_sub_instances);
    z_sub_instance_diff_abs =
        AbsVector(z_sub_instance - previous_z_sub_instance);

    ++k;

		// 加入最大迭代次數限制
    if (k > 10000) {
      cout << "MMSIM reached maximum iterations, forcing exit" << endl;
      break;
    }
  } while (!(z_sub_instance_diff_abs < e));

  for (int i = 0; i < num_instances; ++i) {
    const InstanceId instance_id(i);
    Instance& instance = database_.instance(instance_id);

    if (instance.is_fixed()) {
      continue;
    }

    for (int j = 0; j < instance.num_sub_instances(); ++j) {
      const SubInstanceId sub_instance_id = instance.sub_instance_id(j);
      SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      sub_instance.set_position(
          Point(z(sub_instance_id), sub_instance.position().y()));

      if (j == 0) {
        instance.set_position(
            Point(sub_instance.position().x(), instance.position().y()));
      }
    }
  }

  cout << "Finish MMSIM after " << k << " iterations." << endl;

  auto [total_displacement, site_displacement] = database_.ComputeTotalDisplacement();
  ofstream plot_mmsim("plot_tmp/" + database_.design_name() + "/mmsim.plt");
  database_.Plot(
      plot_mmsim,
      "MMSIM Result: Dis.(in site): " + to_string(site_displacement));
}

void Legalizer::PostMmsim() {

  cout << "Align instances to sites..." << endl;
  AlignInstancesToSites();
  // AlignInstancesToSitesMGL();

  auto [total_displacement, site_displacement] = database_.ComputeTotalDisplacement();
	ofstream plot_al2site("plot_tmp/" + database_.design_name() + "/al2site.plt");
  database_.Plot(
      plot_al2site,
      "Align To Site Result: Dis.(in site) = " + to_string(site_displacement));

	auto [al2site_displacement, al2site_site_displacement] = database_.ComputeTotalDisplacement();
  const long long al2site_hpwl = database_.ComputeTotalHpwl();
  const double al2site_displacement_in_m = al2site_displacement / database_.convert_to_m();
  const double al2site_hpwl_in_m = al2site_hpwl / database_.convert_to_m();

  // cout << "Total displacement after al2site (in m):  " << al2site_displacement_in_m << endl;
  // cout << "Total displacement after al2site (in site):  " << al2site_site_displacement << endl;
  // cout << "HPWL after al2site (in m): " << al2site_hpwl_in_m << endl;

	cout << "Allocate illegal instances..." << endl;
  AllocateIllegalInstances();

  ofstream plot_allo("plot_tmp/" + database_.design_name() + "/allo.plt");
  database_.Plot(
      plot_allo,
      "Allocate Illegal Instances Result: HPWL(in m) = " 
				+ to_string(database_.ComputeTotalHpwl()/ database_.convert_to_m())
			);

  // cout << "Resolve illegal instances..." << endl;
  // ResolveIllegalInstances();

  // ofstream plot_resolve("plot_tmp/" + database_.design_name() + "_resolve.plt");
  // database_.Plot(
  //     plot_resolve,
  //     "Resolve illegal instances Result: HPWL = " + to_string(database_.ComputeTotalHpwl()));

  // cout << "Meet edge spacing constraints..." << endl;
  /* ResolveEdgeSpacingConstraint(); */

  cout << "Check if the result is legal..." << endl;

  if (IsResultLegal()) {
    cout << endl;
    cout << "Legal (^o^)v" << endl;
    cout << endl;

    // ofstream plot_check_postMmsim("plot_tmp/" + database_.design_name() + "_check_postMmsim.plt");
    // database_.Plot(
    //   plot_check_postMmsim,
    //   "Check PostMmsim Result: " + to_string(database_.ComputeTotalDisplacement()));
  } else {
    cout << endl;
    cout << "Illegal (ToT)" << endl;
    cout << endl;
  }
}

void Legalizer::PreDDA() {
	for (int i = 0; i < database_.num_instances(); ++i) {
		const InstanceId instance_id(i);
		Instance& instance = database_.instance(instance_id);
		instance.set_detail_initial_position(instance.position());
		//cout<<instance.position().x()<<"   "<<instance.detail_initial_position().x()<<endl;
	}
}

void Legalizer::SpreadInstances() {
  /* #pragma omp parallel for */
}

void Legalizer::AlignInstancesToNearestRow() {
	const double row_height = Site::height();
	const RowId bottom_row_id(0);
	const RowId top_row_id(database_.num_rows() - 1);
	const double die_min_y = database_.die_rect().min_corner().y();

	// Align instances from left to right.

	for (int i = 0; i < database_.num_instances(); ++i) {
		const InstanceId instance_id(i);
		Instance& instance = database_.instance(instance_id);

		if (instance.is_fixed()) {
			continue;
		}

		const int instance_row_height = instance.num_sub_instances();    
    
    // 計算 instance 的中心 Y 座標 (加上 0.5 * row_height)
    const double instance_center_y = instance.position().y() + 0.5 * row_height;

    RowId nearest_row_id;
		EdgeType edge_type = instance.left_edge_type();  // 使用固定的EdgeType

    if (instance_row_height % 2 == 0) { 
      // 找到最近的 row 的浮點數 ID
      const double nearest_float_row = (instance_center_y - die_min_y) / row_height;

      // 將浮點數 ID 四捨五入到最接近的 *偶數* 整數，透過除以 2.0，四捨五入到整數 k，再乘以 2
      const int k = static_cast<int>(std::round(nearest_float_row / 2.0));
      nearest_row_id = RowId(2 * k);
    } else if (edge_type == EdgeType(2)) {
				// p-type: bottom row必須在power rail (2, 6, 10, ...)
				const double nearest_float_row = (instance_center_y - die_min_y) / row_height;
				const int k = static_cast<int>(std::round((nearest_float_row - 2) / 4.0));
				nearest_row_id = RowId(2 + 4 * k);
		} else if (edge_type == EdgeType(1)) {
				// n-type: bottom row必須在ground rail (0, 4, 8, ...)
				const double nearest_float_row = (instance_center_y - die_min_y) / row_height;
				const int k = static_cast<int>(std::round(nearest_float_row / 4.0));
				nearest_row_id = RowId(4 * k);
		} else {
        // 其他row height
        nearest_row_id = RowId(
            static_cast<int>((instance_center_y - die_min_y) / row_height));
    }		

		RowId aligned_row_id = nearest_row_id;

		if (aligned_row_id < bottom_row_id) {
			aligned_row_id = bottom_row_id;
		} else if (aligned_row_id >
							 top_row_id - instance_row_height + 1) {
			aligned_row_id = top_row_id - instance_row_height + 1;
		}

		const Row& aligned_row = database_.row(aligned_row_id);
		const double aligned_row_y = aligned_row.position().y();

		if (instance.orientation() != aligned_row.orientation()) {
      instance.FlipVertically();
    }

    instance.set_position(Point(instance.position().x(), aligned_row_y));

    for (int j = 0; j < instance.num_sub_instances(); ++j) {
      const SubInstanceId sub_instance_id = instance.sub_instance_id(j);
      SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      sub_instance.set_position(
          Point(instance.position().x(), aligned_row_y + j * row_height));
    }
	}
}

/**
 * @brief AlignInstancesToRows_CapacityAware 函數
 * 
 * 主要改進:
 * 1. 加入 Row Capacity 追蹤，預判每行的剩餘空間
 * 2. 考慮 EdgeType Spacing，避免選擇塞不下的 row
 * 3. 修改 Cost Function，加入容量懲罰和 spacing 成本
 * 
 * 避免 MMSIM 後因為強制加入 spacing 導致大量 cells 被擠出合法區域
 */

void Legalizer::AlignInstancesToRows() {
  const double row_height = Site::height();
  const double site_width = Site::width();
  const RowId bottom_row_id(0);
  const RowId top_row_id(database_.num_rows() - 1);
  const int num_rows = database_.num_rows();

  // ============================================================
  // [新增] Row Usage Tracking 結構
  // ============================================================
  
  // 追蹤每行目前已使用的最右邊 X 座標
  // key: row_id, value: 該行目前最右邊的 X 座標
  vector<double> row_rightmost_x(num_rows, database_.die_rect().min_corner().x());
  
  // 追蹤每行最後一個放置的 Instance ID
  // 用於計算新 cell 與左鄰居的 EdgeType spacing
  vector<InstanceId> last_instance_on_row(num_rows, InstanceId(UNDEFINED_ID));
  
  // 追蹤每行最後一個 instance 的 right edge type
  // 快取以避免重複查詢
  vector<EdgeType> last_right_edge_type_on_row(num_rows, EdgeType(0));

  // ============================================================
  // [新增] Cost function 權重參數
  // ============================================================
  const double overlap_weight = 3.0;
  const double vertical_dead_space_weight = 4.0;
  const double horizontal_dead_space_weight = 0.0;
  
  const double capacity_penalty_weight = 1e6;   // 容量溢出的懲罰（極大值）
  const double spacing_cost_weight = 5.0;       // EdgeType spacing 的成本權重
  const double congestion_penalty_weight = 50.0; // 擁擠度懲罰權重

  // Align instances from left to right.
  SortInstancesByX();

  for (int i = 0; i < database_.num_instances(); ++i) {
    const InstanceId current_instance_id =
        x_and_instance_id_sorted_by_x_[i].second;
    Instance& current_instance = database_.instance(current_instance_id);

    if (current_instance.is_fixed()) {
      continue;
    }

    const int current_instance_row_height =
        current_instance.num_sub_instances();
    const double current_instance_width = current_instance.width();
    const EdgeType current_left_edge_type = current_instance.left_edge_type();

    const RowId nearest_row_id(
        static_cast<int>((current_instance.position().y() + 0.5 * row_height -
                          database_.die_rect().min_corner().y()) /
                         row_height));

    // Find best row.

    RowId best_row_id = nearest_row_id;

    vector<IntervalId> best_interval_ids;
    double best_x = current_instance.position().x();
    double best_cost = numeric_limits<double>::max();

    RowId current_row_id = nearest_row_id;
    for (int j = 0; j < 2 * database_.num_rows(); ++j) {
      if (j % 2 == 0) {
        current_row_id += j;
      } else {
        current_row_id -= j;
      }

      if (current_row_id < bottom_row_id ||
          current_row_id > top_row_id - current_instance_row_height + 1) {
        continue;
      }

      // 10/01 update: SR cell 不能從 pseudo row 開始
      if (current_instance_row_height == 2 && current_row_id % 2 == 1) {
        continue;
      }

      EdgeType edge_type = current_instance.left_edge_type();
      int mod_row_4 = current_row_id % 4;
      if (edge_type == EdgeType(2) && (mod_row_4 == 0 || mod_row_4 == 1)) {
          // p-type: bottom row必須在power rail (2, 3, 6, 7, ...)
          continue;
      } else if (edge_type == EdgeType(1) && (mod_row_4 == 2 || mod_row_4 == 3) ) {
          // n-type: bottom row必須在ground rail (0, 1, 4, 5, 8, ...)
          continue;
      }

      const Row& current_row = database_.row(current_row_id);
      const double current_row_y = current_row.position().y();
      const double y_intrinsic_displacement =
          abs(current_instance.global_placed_position().y() - current_row_y);

      if (y_intrinsic_displacement >= best_cost) {
        break;
      }

      // Meet P/G rail constraints.

      bool is_pg_rail_correct = true;

      // Only consider the rails on metal 1.
      if (current_row.has_rail_on_layer(LayerId(0))) {
        const RailId rail_id = current_row.rail_id_on_layer(LayerId(0));
        const Rail& rail = database_.rail(rail_id);

        // 10/01 update: Wrong rail alignments of even-row-height instances resolved by just flipping vertically.
        if (current_instance_row_height % 2 == 0) {
          bool rail_mismatch = (current_instance.is_bottom_ground() && rail.type() == NetType::POWER) ||
                              (!current_instance.is_bottom_ground() && rail.type() == NetType::GROUND);
          
          if (rail_mismatch) {
            current_instance.FlipVertically();
            is_pg_rail_correct = true;
          }
        }
      }

      if (!is_pg_rail_correct) {
        continue;
      }

      // Meet fence region constraints.

      bool has_interval_of_current_instance_fence_region = true;

      for (int k = 0; k < current_instance_row_height; ++k) {
        const RowId row_id(current_row_id + k);
        const Row& row = database_.row(row_id);

        if (!row.has_interval_of_fence_region(
                current_instance.fence_region_id())) {
          has_interval_of_current_instance_fence_region = false;
        }

        if (!has_interval_of_current_instance_fence_region) {
          break;
        }
      }

      if (!has_interval_of_current_instance_fence_region) {
        continue;
      }

      // ============================================================
      // [新增] 計算 EdgeType Spacing 和 Capacity
      // ============================================================
      
      double max_required_spacing = 0.0;
      double min_available_space = numeric_limits<double>::max();
      double max_congestion_ratio = 0.0;
      bool capacity_overflow = false;
      
      // 檢查此 Instance 佔用的每一行
      for (int k = 0; k < current_instance_row_height; ++k) {
        RowId r_id(current_row_id + k);
        
        // 1. 計算與左鄰居的 EdgeType spacing
        double spacing = 0.0;
        InstanceId left_inst_id = last_instance_on_row[r_id];
        
        if (left_inst_id != InstanceId(UNDEFINED_ID)) {
          // 使用快取的 right edge type
          EdgeType left_right_edge = last_right_edge_type_on_row[r_id];
          spacing = database_.edge_type_spacing(left_right_edge, current_left_edge_type);
        }
        
        max_required_spacing = std::max(max_required_spacing, spacing);
        
        // 2. 計算此行對應 interval 的剩餘空間
        const Row& row = database_.row(r_id);
        if (row.has_interval_of_fence_region_before(
                current_instance.fence_region_id(),
                current_instance.position().x() + current_instance_width)) {
          
          const IntervalId interval_id = row.interval_id_of_fence_region_before(
              current_instance.fence_region_id(),
              current_instance.position().x() + current_instance_width);
          const Interval& interval = database_.interval(interval_id);
          
          // 計算從目前最右邊到 interval 結尾的可用空間
          double rightmost = std::max(row_rightmost_x[r_id], interval.begin());
          double available = interval.end() - rightmost;
          min_available_space = std::min(min_available_space, available);
          
          // 計算擁擠度 (已使用空間 / 總空間)
          double interval_width = interval.end() - interval.begin();
          if (interval_width > 0) {
            double used_width = rightmost - interval.begin();
            double congestion = used_width / interval_width;
            max_congestion_ratio = std::max(max_congestion_ratio, congestion);
          }
        } else {
          // 沒有可用的 interval
          capacity_overflow = true;
          break;
        }
      }
      
      // 3. 檢查容量是否溢出
      double required_space = current_instance_width + max_required_spacing;
      if (!capacity_overflow && required_space > min_available_space) {
        capacity_overflow = true;
      }
      
      // 計算容量相關 cost
      double capacity_cost = capacity_overflow ? capacity_penalty_weight : 0.0;
      double spacing_cost = spacing_cost_weight * max_required_spacing;
      
      // 擁擠度懲罰：當 row 使用率超過 70% 時開始懲罰
      double congestion_cost = 0.0;
      if (max_congestion_ratio > 0.7) {
        congestion_cost = congestion_penalty_weight * pow(max_congestion_ratio, 3);
      }

      // ============================================================
      // Compute cost (保留原有邏輯，加入新的 cost 項)
      // ============================================================

      // 計算死區
      double horizontal_dead_space = 0.0;

      vector<IntervalId> interval_ids;

      // ---- Case 1: can_be_placed_directly ----
      bool can_be_placed_directly = true;
      for (int k = 0; k < current_instance_row_height; ++k) {
        const RowId row_id(current_row_id + k);
        const Row& row = database_.row(row_id);

        if (row.has_interval_of_fence_region_before(
                current_instance.fence_region_id(),
                current_instance.position().x() + current_instance.width())
            ) {
          const IntervalId interval_id = row.interval_id_of_fence_region_before(
              current_instance.fence_region_id(),
              current_instance.position().x() + current_instance.width());
          const Interval& interval = database_.interval(interval_id);

          interval_ids.push_back(interval_id);

          if (interval.end() - interval.begin() < current_instance.width()) {
            can_be_placed_directly = false;
          }

          if (interval.end() <= current_instance.position().x()) {
            can_be_placed_directly = false;
          }
        } else {
          can_be_placed_directly = false;
        }

        if (!can_be_placed_directly) {
          break;
        }
      }

      if (can_be_placed_directly) {
        double min_interval_end = numeric_limits<double>::max();
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          if (interval.end() < min_interval_end) {
            min_interval_end = interval.end();
          }
        }

        double max_interval_begin = 0.0;
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          if (interval.begin() > max_interval_begin) {
            max_interval_begin = interval.begin();
          }
        }

        double current_instance_new_x = current_instance.position().x();
        if (current_instance_new_x + current_instance.width() >
            min_interval_end) {
          current_instance_new_x = min_interval_end - current_instance.width();
        } else if (current_instance_new_x < max_interval_begin) {
          current_instance_new_x = max_interval_begin;
        }
        
        // [新增] 考慮 spacing 後的最小 X 座標
        for (int k = 0; k < current_instance_row_height; ++k) {
          RowId r_id(current_row_id + k);
          if (last_instance_on_row[r_id] != InstanceId(UNDEFINED_ID)) {
            double min_x_with_spacing = row_rightmost_x[r_id] + 
                database_.edge_type_spacing(last_right_edge_type_on_row[r_id], current_left_edge_type);
            current_instance_new_x = std::max(current_instance_new_x, min_x_with_spacing);
          }
        }
        
        // 確保不超過 interval 邊界
        if (current_instance_new_x + current_instance.width() > min_interval_end) {
          current_instance_new_x = min_interval_end - current_instance.width();
        }
        
        const double x_intrinsic_displacement =
            abs(current_instance_new_x - current_instance.position().x());

        double overlap = 0.0;
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          overlap += interval.ComputeAccumulatedOverlap(
              current_instance_new_x, current_instance.width());
        }

        // 11/05 update: 計算死區
        double vertical_dead_space = 
            CalculateVerticalDeadSpace(current_instance_id, current_row_id, current_instance_new_x);

        // [修改] Cost function - 加入新的 cost 項
        const double cost = y_intrinsic_displacement + x_intrinsic_displacement + 
                            overlap_weight * overlap +
                            vertical_dead_space_weight * vertical_dead_space + 
                            horizontal_dead_space_weight * horizontal_dead_space +
                            capacity_cost +           // [新增] 容量溢出懲罰
                            spacing_cost +            // [新增] Spacing 成本
                            congestion_cost;          // [新增] 擁擠度懲罰

        if (cost < best_cost) {
          best_cost = cost;
          best_x = current_instance_new_x;
          best_row_id = current_row_id;
          best_interval_ids = interval_ids;
        }
      }

      interval_ids.clear();

      // ---- Case 2: can_be_placed_on_previous_interval ----
      bool can_be_placed_on_previous_interval = true;
      for (int k = 0; k < current_instance_row_height; ++k) {
        const RowId row_id(current_row_id + k);
        const Row& row = database_.row(row_id);

        if (row.has_interval_of_fence_region_before(
                current_instance.fence_region_id(),
                current_instance.position().x())) {
          const IntervalId interval_id = row.interval_id_of_fence_region_before(
              current_instance.fence_region_id(),
              current_instance.position().x());
          const Interval& interval = database_.interval(interval_id);

          interval_ids.push_back(interval_id);

          if (interval.end() - interval.begin() < current_instance.width()) {
            can_be_placed_on_previous_interval = false;
          }

          if (interval.end() > current_instance.position().x()) {
            can_be_placed_on_previous_interval = false;
          }
        } else {
          can_be_placed_on_previous_interval = false;
        }

        if (!can_be_placed_on_previous_interval) {
          break;
        }
      }

      if (can_be_placed_on_previous_interval) {
        double min_interval_end = numeric_limits<double>::max();
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          if (interval.end() < min_interval_end) {
            min_interval_end = interval.end();
          }
        }

        double current_instance_new_x =
            min_interval_end - current_instance.width();
        
        // [新增] 考慮 spacing 後的最小 X 座標
        for (int k = 0; k < current_instance_row_height; ++k) {
          RowId r_id(current_row_id + k);
          if (last_instance_on_row[r_id] != InstanceId(UNDEFINED_ID)) {
            double min_x_with_spacing = row_rightmost_x[r_id] + 
                database_.edge_type_spacing(last_right_edge_type_on_row[r_id], current_left_edge_type);
            current_instance_new_x = std::max(current_instance_new_x, min_x_with_spacing);
          }
        }
        
        const double x_intrinsic_displacement =
            abs(current_instance_new_x - current_instance.position().x());

        double overlap = 0.0;
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          overlap += interval.ComputeAccumulatedOverlap(
              current_instance_new_x, current_instance.width());
        }

        // 11/05 update: 計算死區
        double vertical_dead_space = 
            CalculateVerticalDeadSpace(current_instance_id, current_row_id, current_instance_new_x);

        // [修改] Cost function
        const double cost = y_intrinsic_displacement + x_intrinsic_displacement + 
                            overlap_weight * overlap +
                            vertical_dead_space_weight * vertical_dead_space + 
                            horizontal_dead_space_weight * horizontal_dead_space +
                            capacity_cost +
                            spacing_cost +
                            congestion_cost;

        if (cost < best_cost) {
          best_cost = cost;
          best_x = current_instance_new_x;
          best_row_id = current_row_id;
          best_interval_ids = interval_ids;
        }
      }

      interval_ids.clear();

      // ---- Case 3: can_be_placed_on_next_interval ----
      bool can_be_placed_on_next_interval = true;
      for (int k = 0; k < current_instance_row_height; ++k) {
        const RowId row_id(current_row_id + k);
        const Row& row = database_.row(row_id);

        if (row.has_interval_of_fence_region_after(
                current_instance.fence_region_id(),
                current_instance.position().x() + current_instance.width())) {
          const IntervalId interval_id = row.interval_id_of_fence_region_after(
              current_instance.fence_region_id(),
              current_instance.position().x() + current_instance.width());
          const Interval& interval = database_.interval(interval_id);

          interval_ids.push_back(interval_id);

          if (interval.end() - interval.begin() < current_instance.width()) {
            can_be_placed_on_next_interval = false;
          }
        } else {
          can_be_placed_on_next_interval = false;
        }

        if (!can_be_placed_on_next_interval) {
          break;
        }
      }

      if (can_be_placed_on_next_interval) {
        double max_interval_begin = 0.0;
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          if (interval.begin() > max_interval_begin) {
            max_interval_begin = interval.begin();
          }
        }

        double current_instance_new_x = max_interval_begin;
        
        // [新增] 對於 next interval，重新計算 spacing（因為可能是新的 interval）
        // 這裡的 spacing 計算需要考慮 next interval 中已有的 cells
        // 但由於 next interval 可能還沒有 cells，暫時只檢查 interval 邊界
        
        const double x_intrinsic_displacement =
            abs(current_instance_new_x - current_instance.position().x());

        double overlap = 0.0;
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);

          overlap += interval.ComputeAccumulatedOverlap(
              current_instance_new_x, current_instance.width());
        }

        // 11/05 update: 計算死區
        double vertical_dead_space = 
            CalculateVerticalDeadSpace(current_instance_id, current_row_id, current_instance_new_x);

        // [修改] Cost function
        // 注意: 對於 next_interval，capacity_cost 和 congestion_cost 需要重新計算
        // 因為它可能是不同的 interval
        double next_interval_capacity_cost = 0.0;
        double next_interval_congestion_cost = 0.0;
        
        // 簡化處理：next interval 通常是較空的，給予較低的懲罰
        // 但仍需確保有足夠空間
        for (IntervalId id : interval_ids) {
          const Interval& interval = database_.interval(id);
          if (interval.end() - interval.begin() < current_instance_width) {
            next_interval_capacity_cost = capacity_penalty_weight;
            break;
          }
        }

        const double cost = y_intrinsic_displacement + x_intrinsic_displacement + 
                            overlap_weight * overlap +
                            vertical_dead_space_weight * vertical_dead_space + 
                            horizontal_dead_space_weight * horizontal_dead_space +
                            next_interval_capacity_cost +
                            spacing_cost +  // spacing_cost 仍然適用
                            next_interval_congestion_cost;

        if (cost < best_cost) {
          best_cost = cost;
          best_x = current_instance_new_x;
          best_row_id = current_row_id;
          best_interval_ids = interval_ids;
        }
      }
    }
    
    // Save best result.

    const Row& best_row = database_.row(best_row_id);

    if (current_instance.orientation() != best_row.orientation()) {
      current_instance.FlipVertically();
    }

    current_instance.set_position(Point(best_x, best_row.position().y()));

    for (int j = 0; j < current_instance.num_sub_instances(); ++j) {
      const SubInstanceId sub_instance_id = current_instance.sub_instance_id(j);
      const IntervalId interval_id = best_interval_ids.at(j);
      SubInstance& sub_instance = database_.sub_instance(sub_instance_id);
      Interval& interval = database_.interval(interval_id);

      sub_instance.set_position(
          Point(best_x, best_row.position().y() + j * row_height));

      sub_instance.set_interval_id(interval_id);
      interval.add_sub_instance_id(sub_instance_id, best_x,
                                   sub_instance.width());
    }

    // ============================================================
    
    const double new_rightmost_x = best_x + current_instance.width();
    const EdgeType current_right_edge_type = current_instance.right_edge_type();
    
    for (int k = 0; k < current_instance_row_height; ++k) {
      RowId r_id(best_row_id + k);
      
      // 更新該行的最右邊座標
      if (new_rightmost_x > row_rightmost_x[r_id]) {
        row_rightmost_x[r_id] = new_rightmost_x;
        last_instance_on_row[r_id] = current_instance_id;
        last_right_edge_type_on_row[r_id] = current_right_edge_type;
      }
    }
  }
}

void Legalizer::AlignInstancesToSites() {
  const double die_right_x = database_.die_rect().max_corner().x();
  const double site_width = Site::width();
  const double row_height = Site::height();
  const int num_sites_limit = static_cast<int>(
      database_.num_rows() / 1 * row_height / site_width);  // TODO: Tune.
  cout << "num_sites_limit: " << num_sites_limit << endl;

  SortInstancesByRowHeightByX();

  for (int h = x_and_instance_id_sorted_by_x_by_row_height_.size() - 1; h >= 0;
       --h) {
    const auto& x_and_instance_id_sorted_by_x =
        x_and_instance_id_sorted_by_x_by_row_height_[h];

    for (int i = 0; i < x_and_instance_id_sorted_by_x.size(); ++i) {
      const InstanceId current_instance_id =
          x_and_instance_id_sorted_by_x[i].second;
      Instance& current_instance = database_.instance(current_instance_id);

      if (current_instance.is_fixed()) {
        continue;
      }

      const int current_instance_site_width =
          static_cast<int>(ceil(current_instance.width() / site_width));
      const int nearest_site_idx_x =
          static_cast<int>((current_instance.position().x() + 0.5 * site_width -
                            database_.die_rect().min_corner().x()) /
                           site_width);
      const double nearest_site_x = database_.die_rect().min_corner().x() +
                                    nearest_site_idx_x * site_width;

      bool is_trial_successful = false;
      double best_x = die_right_x;
      for (int j = 0; j < num_sites_limit; ++j) {
        const double site_x = nearest_site_x + j * site_width;

        if (site_x + current_instance.width() > die_right_x) {
          break;
        }

        bool are_sites_available = true;
        bool is_overlap = false;
        for (int k = 0; k < current_instance.num_sub_instances(); ++k) {
          const SubInstanceId sub_instance_id =
              current_instance.sub_instance_id(k);
          const SubInstance& sub_instance =
              database_.sub_instance(sub_instance_id);

          for (int l = 0; l < current_instance_site_width; ++l) {
            const SiteId site_id = database_.site_id_by_position(
                Point(site_x + l * site_width, sub_instance.position().y()));
            const Site& site = database_.site(site_id);

            if (!site.is_valid() || site.has_sub_instance() ||
                site.fence_region_id() != current_instance.fence_region_id()) {
              are_sites_available = false;

              if (site.has_sub_instance()) {
                is_overlap = true;
              }

              break;
            }
          }

          if (!are_sites_available) {
            break;
          }
        }

        if (are_sites_available) {
          // const double displacement_limit = 1000 * site_width;  // TODO: Tune.
          const double displacement =
              abs(site_x - current_instance.global_placed_position().x());

          // if (displacement < displacement_limit) {
            // Check EdgeType spacing before accepting this position
						if (CheckEdgeTypeSpacing(current_instance_id, site_x, 
																		current_instance.position().y())) {
							best_x = site_x;
							break;  // 找到合法位置，跳出循環
						} else {
							// EdgeType spacing violation, continue searching
							continue;
						}
            /* } else { */
            /*   if (TryPlaceInstance(current_instance_id, site_x, */
            /*                        displacement / 2)) { */
            /*     is_trial_successful = true; */
            /*   } */
          // }

          break;
        }
      }

      /* if (is_trial_successful) { */
      /*   continue; */
      /* } */

      // if (best_x == die_right_x) {
        // if (TryPlaceInstance(current_instance_id, nearest_site_x,
        //                      50 * site_width)) {
        //   is_trial_successful = true;
        // }
        // cout << " Case: best_x == die_right_x, instance name: " 
        //      << current_instance.name() << endl;
      // }

      if (is_trial_successful) {
        continue;
      }

      if (best_x == die_right_x) {
        illegal_instance_ids_by_row_height_
            .at(current_instance.num_sub_instances() - 1)
            .push_back(current_instance_id);
      }

      current_instance.set_position(
          Point(best_x, current_instance.position().y()));
			database_.UpdateInstanceSubInstancePositions(current_instance_id);

      if (best_x != die_right_x) {
        FillInstanceSites(current_instance_id);
      }
    }
  }

  cout << "==== Illegal instances:" << endl;
  for (int i = 0; i < illegal_instance_ids_by_row_height_.size(); ++i) {
    cout << "      "
         << "# of " << i + 1
         << "-row-height: " << illegal_instance_ids_by_row_height_[i].size()
         << endl;
  }
}

void Legalizer::AllocateIllegalInstances() {
  const double row_height = Site::height();
  const double site_width = Site::width();
  const int num_rows = database_.num_rows();
  const int num_row_sites = database_.num_sites() / num_rows;
  const RowId bottom_row_id(0);
  const RowId top_row_id(database_.num_rows() - 1);
  const int left_site = 0;
  const int right_site = num_row_sites - 1;

	// 判斷是否需要檢查 fence region
  const bool has_fence_regions = (database_.num_fence_regions() > 0);

  for (int h = database_.max_instance_row_height() - 1; h >= 0; --h) {
    for (int i = 0; i < illegal_instance_ids_by_row_height_.at(h).size(); i++) {
      const InstanceId current_instance_id =
          illegal_instance_ids_by_row_height_.at(h)[i];
      Instance& current_instance = database_.instance(current_instance_id);

      const double current_instance_x =
          current_instance.global_placed_position().x();
      const double current_instance_y =
          current_instance.global_placed_position().y();
      const double current_instance_width = current_instance.width();
      const int current_instance_site_width =
          static_cast<int>(ceil(current_instance.width() / site_width));
      const int current_instance_row_height =
          current_instance.num_sub_instances();
      RowId nearest_row_id(
          static_cast<int>((current_instance_y + 0.5 * row_height -
                            database_.die_rect().min_corner().y()) /
                           row_height));
      int nearest_row_site =
          static_cast<int>((current_instance_x + 0.5 * site_width -
                            database_.die_rect().min_corner().x()) /
                           site_width);

      // Fence Region information
      const FenceRegionId fenge_region_id = current_instance.fence_region_id();

      if (nearest_row_id < bottom_row_id) {
        nearest_row_id = bottom_row_id;
      } else if (nearest_row_id >
                 top_row_id - current_instance_row_height + 1) {
        nearest_row_id = top_row_id - current_instance_row_height + 1;
      }

      assert(nearest_row_id >= bottom_row_id &&
             nearest_row_id <= top_row_id - current_instance_row_height + 1);

      // Find start point in fence region position
      Row& near_row = database_.row(nearest_row_id);
			const int max_row_search_range = (database_.num_rows()>410) ? 50 : 2 * database_.num_rows(); // 只搜索附近 50 個 rows

      if (!near_row.has_interval_of_fence_region(fenge_region_id)) {
        for (int j = 0; j < max_row_search_range; ++j) {
          if (j % 2 == 0) {
            nearest_row_id += j;
          } else {
            nearest_row_id -= j;
          }
          if (nearest_row_id < bottom_row_id ||
              nearest_row_id > top_row_id - current_instance_row_height + 1) {
            continue;
          }
          assert(nearest_row_id >= bottom_row_id &&
                 nearest_row_id <=
                     top_row_id - current_instance_row_height + 1);

          const Row& test_row = database_.row(nearest_row_id);
          if (test_row.has_interval_of_fence_region(fenge_region_id)) {
            near_row = test_row;
            break;
          }
        }
      }

      if (near_row.has_interval_of_fence_region_before(fenge_region_id,
                                                       current_instance_x)) {
        const IntervalId before_interval_id =
            near_row.interval_id_of_fence_region_before(fenge_region_id,
                                                        current_instance_x);
        const Interval& before_interval =
            database_.interval(before_interval_id);
        const double interval_start = before_interval.begin();
        const double interval_end = before_interval.end();
        if (interval_start < current_instance_x &&
            current_instance_x + current_instance_width < interval_end) {
          // case C
        } else {
          // case D case E
          nearest_row_site = static_cast<int>(
              (interval_end - site_width * current_instance_site_width +
               0.5 * site_width - database_.die_rect().min_corner().x()) /
              site_width);
        }
      } else {
        const IntervalId after_has_interval_id =
            near_row.interval_id_of_fence_region_after(fenge_region_id,
                                                       current_instance_x);
        const Interval& after_interval =
            database_.interval(after_has_interval_id);
        const double interval_start = after_interval.begin();
        nearest_row_site =
            static_cast<int>((interval_start + 0.5 * site_width -
                              database_.die_rect().min_corner().x()) /
                             site_width);
      }

      double displacement;
      double displacement_x;
      double displacement_y;
      double best_displacement = numeric_limits<double>::max();
      int best_site_x = 0;
      int best_site_y = 0;

      RowId current_row_id = nearest_row_id;
      bool out_of_loop = false;
			bool found_legal_position = false;
      for (int j = 0; j < max_row_search_range; ++j) {
        if (out_of_loop) {
          break;
        }
        if (j % 2 == 0) {
          current_row_id += j;
        } else {
          current_row_id -= j;
        }

        // Meet top and bottom row
        if (current_row_id < bottom_row_id ||
            current_row_id > top_row_id - current_instance_row_height + 1) {
          continue;
        }

        assert(current_row_id >= bottom_row_id &&
               current_row_id <= top_row_id - current_instance_row_height + 1);

        const Row& current_row = database_.row(current_row_id);
        // meet fence region constraint
        if (!current_row.has_interval_of_fence_region(fenge_region_id)) {
          continue;
        }
        const double site_y = current_row.position().y();

        // Meet P/G rail constraints.
        bool is_pg_rail_correct = true;

				// Only consider the rails on metal 1.
				if (current_row.has_rail_on_layer(LayerId(0))) {
					const RailId rail_id = current_row.rail_id_on_layer(LayerId(0));
					const Rail& rail = database_.rail(rail_id);

					// 10/01 update: Wrong rail alignments of even-row-height instances resolved by just flipping vertically.
					if (current_instance_row_height % 2 == 0) {
						bool rail_mismatch = (current_instance.is_bottom_ground() && rail.type() == NetType::POWER) ||
																(!current_instance.is_bottom_ground() && rail.type() == NetType::GROUND);
						
						if (rail_mismatch) {
							current_instance.FlipVertically();
							is_pg_rail_correct = true;
						}
					}
				}

				// 10/01 update: SR cell 不能從 pseudo row 開始
				if (current_instance_row_height == 2 && current_row_id % 2 == 1) {
					is_pg_rail_correct = false;
				}

        if (!is_pg_rail_correct) {
          continue;
        }

        int current_row_site = nearest_row_site;
        for (int k = 0; k < 2 * num_row_sites; k++) {
          if (k % 2 == 0) {
            current_row_site += k;
          } else {
            current_row_site -= k;
          }
          // Meet left and right site
          if ((current_row_site < left_site) ||
              ((current_row_site + current_instance_site_width) >
               (right_site + 1))) {
            continue;
          }

          // decide position
          const double site_x = current_row_site * site_width;

          // check sub_instance bottom to top
          bool jump_out_of_loop = false;
          for (int m = 0; m < current_instance.num_sub_instances(); ++m) {
            // check sub_instance left to right
            for (int n = 0; n < current_instance_site_width; ++n) {
              const SiteId site_id = database_.site_id_by_position(
                  Point(site_x + n * site_width, site_y + m * row_height));
              const Site& site = database_.site(site_id);
              const FenceRegionId& site_fenge_region_id =
                  site.fence_region_id();
              if (!site.is_valid() || site.has_sub_instance() ||
                  site_fenge_region_id != fenge_region_id) {
                jump_out_of_loop = true;
                break;
              }
            }
            if (jump_out_of_loop) {
              break;
            }
          }
          if (jump_out_of_loop) {
            continue;
          }

					// 10/14 update: Check EdgeType spacing constraints
					if (!CheckEdgeTypeSpacing(current_instance_id, site_x, site_y)) {
						continue;
					}

          displacement_x = fabs(site_x - current_instance_x);
          displacement_y = fabs(site_y - current_instance_y);
          displacement = displacement_x + displacement_y;
          if (displacement < best_displacement) {
            best_displacement = displacement;
            best_site_x = site_x;
            best_site_y = site_y;
            if (displacement_x < row_height) {
              out_of_loop = true;
            }
            break;
          }
        }
      }

      current_instance.set_position(Point(best_site_x, best_site_y));

      const RowId best_row_id(
          (best_site_y - database_.die_rect().min_corner().y()) / row_height);

      assert(best_row_id >= bottom_row_id &&
             best_row_id <= top_row_id - current_instance_row_height + 1);

      const Row& best_row = database_.row(best_row_id);

      if (current_instance.orientation() != best_row.orientation()) {
        current_instance.FlipVertically();
      }

      for (int j = 0; j < current_instance.num_sub_instances(); ++j) {
        const SubInstanceId sub_instance_id =
            current_instance.sub_instance_id(j);
        SubInstance& sub_instance = database_.sub_instance(sub_instance_id);
        sub_instance.set_position(
            Point(current_instance.position().x(),
                  current_instance.position().y() + j * row_height));

        if (sub_instance.position().x() <
            database_.die_rect().max_corner().x()) {
          for (int k = 0; k < current_instance_site_width; ++k) {
            const SiteId site_id = database_.site_id_by_position(
                Point(current_instance.position().x() + k * site_width,
                      current_instance.position().y() + j * row_height));
            Site& site = database_.site(site_id);
            site.set_sub_instance_id(sub_instance_id);
          }
        }
      }
    }
  }
}

/**
 * @brief (高效版) 計算因垂直間隙(gap)造成的死區面積。
 * * 此函式使用 "Sandwich Rule" 透過 site 迭代來計算死區。
 * 為了在 `AlignInstancesToRows` 階段 (此時 `Site` 物件尚未填充)
 * 查詢佔用情況，它會使用一個輔助的 lambda 函式 `IsSiteOccupiedAtThisStage`，
 * 該函式會查詢 `Row` 和 `Interval` 物件 (它們在此階段已被填充) 
 * 上的 `ComputeAccumulatedOverlap`。
 *
 * @param current_instance_id 正在評估的 instance 的 ID
 * @param target_row_id       current_instance 提議的起始 (bottom) row ID
 * @param candidate_x         current_instance 提議的 X 座標
 * @return                    計算出的垂直死區面積。
 */
double Legalizer::CalculateVerticalDeadSpace(const InstanceId current_instance_id,
                                            RowId target_row_id, double candidate_x) {

    double total_vertical_dead_space = 0.0;
    const Instance& current_instance = database_.instance(current_instance_id);

    // --- 1. 獲取必要的幾何常數 ---
    const double row_height = Site::height();
    const double site_width = Site::width();
    const double die_min_x = database_.die_rect().min_corner().x();
    const RowId top_row_id(database_.num_rows() - 1);
    const RowId bottom_row_id(0);

    // --- 2. 輔助函式 (Lambda) ---
    //    此函式檢查在 "AlignInstancesToRows" 階段，某個 site 是否已被佔用。
    //    它透過查詢 Row -> Interval -> SubInstances 來實現。
    auto IsSiteOccupiedAtThisStage = [&](RowId row_id, double site_x) -> bool {
        // 檢查 row_id 是否在合法範圍內
        if (row_id < bottom_row_id || row_id > top_row_id) {
            return false;
        }
        
        const Row& row = database_.row(row_id);

        // 遍歷該 row 上的所有 intervals
        for (int j = 0; j < row.num_intervals(); ++j) {
            const IntervalId interval_id = row.interval_id(j);
            const Interval& interval = database_.interval(interval_id);

            // 優化：如果 site_x 不在 interval 範圍內，跳過
            // (假設 interval.begin() 和 interval.end() 可以被存取)
            if (site_x >= interval.end() || (site_x + site_width) <= interval.begin()) {
                continue;
            }

            // 使用 ComputeAccumulatedOverlap 檢查此 site 是否有重疊
            //
            double overlap = interval.ComputeAccumulatedOverlap(site_x, site_width);
            
            if (overlap > 1e-9) { // 使用 epsilon 進行浮點數比較
                return true; // 此 site 被佔用
            }
        }
        return false; // 此 site 未被佔用
    };


    // --- 3. 計算 Instance 的提議邊界 ---
    const RowId current_bottom_row = target_row_id;
    const RowId current_top_row(target_row_id + current_instance.num_sub_instances() - 1);

    const int current_instance_site_width =
        static_cast<int>(ceil(current_instance.width() / site_width));

    // (使用您範例中的邏輯) 計算 instance 的起始 site X 索引
    // **注意**: 這裡使用 candidate_x (提議的 X)
    const int start_site_idx_x =
        static_cast<int>((candidate_x - die_min_x) / site_width);

    // --- 4. 遍歷 instance 水平範圍內的所有 sites ---
    for (int l = 0; l < current_instance_site_width; ++l) {
        
        const double site_x = die_min_x + (start_site_idx_x + l) * site_width;

        // --- 5. 檢查上方死區 (Sandwich Rule) ---
        const RowId gap_row_above(current_top_row + 1);
        const RowId neighbor_row_above(current_top_row + 2);

        // 檢查 "neighbor" row 是否都在晶片範圍內
        if (neighbor_row_above <= top_row_id) {
            
            // "Sandwich Rule": (N+1) 是空的, 且 (N+2) 是滿的
            if (!IsSiteOccupiedAtThisStage(gap_row_above, site_x) &&
                 IsSiteOccupiedAtThisStage(neighbor_row_above, site_x)) 
            {
                total_vertical_dead_space += site_width;
            }
        }

        // --- 6. 檢查下方死區 (Sandwich Rule) ---
        const RowId gap_row_below (current_bottom_row - 1);
        const RowId neighbor_row_below (current_bottom_row - 2);

        // 檢查 "neighbor" row 是否都在晶片範圍內
        if (neighbor_row_below >= bottom_row_id) {

            // "Sandwich Rule": (N-1) 是空的, 且 (N-2) 是滿的
            if (!IsSiteOccupiedAtThisStage(gap_row_below, site_x) &&
                 IsSiteOccupiedAtThisStage(neighbor_row_below, site_x))
            {
                total_vertical_dead_space += site_width;
            }
        }
    } // end horizontal site loop

    return total_vertical_dead_space;
}         

void Legalizer::ResolveIllegalInstances() {
  const double site_width = Site::width();
  const double row_height = Site::height();

  for (int i = 0; i < database_.num_instances(); ++i) {
    const InstanceId instance_id(i);
    const Instance& instance = database_.instance(instance_id);

    if (instance.is_fixed()) {
      continue;
    }

    const int instance_site_width =
        static_cast<int>(instance.width() / site_width);

    for (int j = 0; j < instance.num_sub_instances(); ++j) {
      const SubInstanceId sub_instance_id(instance.sub_instance_id(j));
      const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      for (int k = 0; k < instance_site_width; ++k) {
        const SiteId site_id(database_.site_id_by_position(
            Point(sub_instance.position().x() + k * site_width,
                  sub_instance.position().y())));
        const Site& site = database_.site(site_id);

        if (!site.is_valid() ||
            site.fence_region_id() != instance.fence_region_id() ||
            site.sub_instance_id() != sub_instance_id) {
          cout << "Fixing Wrong site:" << endl;
          cout << "  instance: " << instance.name() << " at "
               << instance.position() << endl;
          TryPlaceInstance(instance_id, instance.position().x(), 100 * site_width);

        }
      }
    }
  }
}


void Legalizer::ResolveEdgeSpacingConstraint() {
  SortInstancesByX();

  for (int i = 0; i < x_and_instance_id_sorted_by_x_.size(); ++i) {
    const InstanceId instance_id = x_and_instance_id_sorted_by_x_[i].second;

    vector<InstanceId> right_instance_ids =
        FindAdjacentInstances(instance_id, false,
                              (database_.die_rect().max_corner().x() -
                               database_.die_rect().min_corner().x()));

    if (right_instance_ids.empty()) {
      continue;
    }

    const Instance& instance = database_.instance(instance_id);
    const EdgeType instance_right_edge_type = instance.right_edge_type();

    for (int i = 0; i < right_instance_ids.size(); ++i) {
      const InstanceId right_instance_id(right_instance_ids[i]);
      Instance& right_instance = database_.instance(right_instance_id);
      const double distance = right_instance.position().x() -
                              (instance.position().x() + instance.width());
      const EdgeType right_instance_left_edge_type =
          right_instance.left_edge_type();
      const double edge_spacing_limit = database_.edge_type_spacing(
          instance_right_edge_type, right_instance_left_edge_type);

      if (distance < edge_spacing_limit) {
        right_instance.FlipHorizontally();
      }
    }
  }
}

void Legalizer::SortInstancesByX() {
  x_and_instance_id_sorted_by_x_.clear();

  for (int i = 0; i < database_.num_instances(); ++i) {
    const InstanceId instance_id(i);
    const Instance& instance = database_.instance(instance_id);

    x_and_instance_id_sorted_by_x_.push_back(
        make_pair(instance.position().x(), instance_id));
  }

  sort(x_and_instance_id_sorted_by_x_.begin(),
       x_and_instance_id_sorted_by_x_.end(),
       [](const pair<double, InstanceId>& pair_a,
          const pair<double, InstanceId>& pair_b) {
         return pair_a.first < pair_b.first;
       });
}

void Legalizer::SortInstancesByRowHeightByX() {
  for (int i = 0; i < x_and_instance_id_sorted_by_x_by_row_height_.size();
       ++i) {
    const int instance_row_height = i + 1;
    auto& x_and_instance_id_sorted_by_x =
        x_and_instance_id_sorted_by_x_by_row_height_[i];

    x_and_instance_id_sorted_by_x.clear();

    for (int j = 0;
         j < database_.num_instances_of_row_height(instance_row_height); ++j) {
      const InstanceId instance_id(
          database_.instance_id_by_row_height(instance_row_height, j));
      const Instance& instance = database_.instance(instance_id);

      x_and_instance_id_sorted_by_x.push_back(
          make_pair(instance.position().x(), instance_id));
    }
  }

  for (int i = 0; i < x_and_instance_id_sorted_by_x_by_row_height_.size();
       ++i) {
    auto& x_and_instance_id_sorted_by_x =
        x_and_instance_id_sorted_by_x_by_row_height_[i];

    sort(x_and_instance_id_sorted_by_x.begin(),
         x_and_instance_id_sorted_by_x.end(),
         [](const pair<double, InstanceId>& pair_a,
            const pair<double, InstanceId>& pair_b) {
           return pair_a.first < pair_b.first;
         });
  }
}

bool Legalizer::IsResultLegal() {
  const double site_width = Site::width();
  const double row_height = Site::height();
	bool is_legal = true;
	bool has_out_of_chip_violation = false;
	bool has_wrong_site_violation = false;
	bool has_wrong_PG_rail_violation = false;

  for (int i = 0; i < database_.num_instances(); ++i) {
    const InstanceId instance_id(i);
    const Instance& instance = database_.instance(instance_id);

    if (instance.is_fixed()) {
      continue;
    }

    if (instance.position().x() < database_.die_rect().min_corner().x() ||
        instance.position().y() < database_.die_rect().min_corner().y() ||
        instance.position().x() + instance.width() >
            database_.die_rect().max_corner().x() ||
        instance.position().y() + instance.height() >
            database_.die_rect().max_corner().y()) {
      cout << "[HARD] Out of chip:" << endl;
      cout << "  instance: " << instance.name() << " at " << instance.position() << " to (" 
					 << instance.position().x() + instance.width() << " , " << instance.position().y() + instance.height() 
           << " ) " << endl;
			is_legal = false;
			has_out_of_chip_violation = true;

      // return false;
    }

		if (has_out_of_chip_violation) 
			cout << "  Violation Type: Out of Chip" << endl;

    const int instance_site_width =
        static_cast<int>(instance.width() / site_width);

    for (int j = 0; j < instance.num_sub_instances(); ++j) {
      const SubInstanceId sub_instance_id(instance.sub_instance_id(j));
      const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      for (int k = 0; k < instance_site_width; ++k) {
        const SiteId site_id(database_.site_id_by_position(
            Point(sub_instance.position().x() + k * site_width,
                  sub_instance.position().y())));
        const Site& site = database_.site(site_id);

        if (!site.is_valid() ||
            site.fence_region_id() != instance.fence_region_id() ||
            site.sub_instance_id() != sub_instance_id) {
          // cout << "[HARD] Wrong site:" << endl;
          // cout << "  instance: " << instance.name() << " at "
          //      << instance.position() << endl;

          is_legal = false;
					has_wrong_site_violation = true;
					// return false;
        }
      }
    }
  }
	if (has_wrong_site_violation) 
			cout << "  Violation Type: Wrong Site Assignment" << endl;

  for (int i = 0; i < database_.num_instances(); ++i) {
    const InstanceId instance_id(i);
    const Instance& instance = database_.instance(instance_id);

    if (instance.is_fixed()) {
      continue;
    }

    const RowId row_id(static_cast<int>(
        (instance.position().y() - database_.die_rect().min_corner().y()) /
        row_height));
    const Row& row = database_.row(row_id);

    if (instance.orientation() != row.orientation() &&
        FlipOrientation(instance.orientation()) != row.orientation()) {
      cout << "[HARD] Wrong P/G rail alignment:" << endl;
      cout << "  instance: " << instance.name() << " at " << instance.position()
           << endl;

      is_legal = false;
			has_wrong_PG_rail_violation = true;
			// return false;
    }
  }
	if (has_wrong_PG_rail_violation) 
			cout << "  Violation Type: Wrong P/G Rail Alignment" << endl;

  // Check edge spacing constraint.

	cout << "Checking EdgeType spacing constraints..." << endl;

	const bool has_edge_spacing_violation = CheckAndReportEdgeTypeViolations();

	if (!has_edge_spacing_violation) {
		cout << "All EdgeType spacing constraints satisfied." << endl;
	}
	else {
		is_legal = false;
	}

	return is_legal ? true : false;
}


bool Legalizer::CheckEdgeTypeSpacing(InstanceId instance_id, double proposed_x, double proposed_y) {
  const Instance& instance = database_.instance(instance_id);
  const double site_width = Site::width();
  const double row_height = Site::height();
  const double die_min_y = database_.die_rect().min_corner().y();
  
  // Get instance dimensions
  const double instance_width = instance.width();
  const int instance_row_height = instance.num_sub_instances();
  
  // 計算基於 proposed_y 的 EdgeType
  EdgeType proposed_left_edge, proposed_right_edge;
  proposed_left_edge = instance.left_edge_type();
  proposed_right_edge = instance.right_edge_type();
  
  const int bottom_row_idx = static_cast<int>((proposed_y - die_min_y) / row_height);
	const int top_row_idx = static_cast<int>((proposed_y + instance.height() - die_min_y) / row_height);
  
  // if (instance_row_height == 3) {
  //   // 3-row-height (HRE cell) 的 EdgeType 判斷
  //   if (bottom_row_idx % 4 == 0 || top_row_idx % 4 == 0) {
  //     // Bottom row aligns with ground rail -> n-type
  //     proposed_left_edge = proposed_right_edge = EdgeType(1);
  //   } else if ((bottom_row_idx - 2) % 4 == 0 || (top_row_idx - 2) % 4 == 0) {
  //     // Bottom row aligns with power rail -> p-type
  //     proposed_left_edge = proposed_right_edge = EdgeType(2);
  //   } else {
  //     // Pseudo row - check top row
	// 		// Both top and bottom are pseudo rows - use current EdgeType
	// 		proposed_left_edge = instance.left_edge_type();
	// 		proposed_right_edge = instance.right_edge_type();
  //   }
  // } else if (instance_row_height == 2) {
  //   // 2-row-height (SR cell) - EdgeType 0
  //   proposed_left_edge = proposed_right_edge = EdgeType(0);
  // } else {
  //   // Single row or other heights - use current EdgeType
  //   proposed_left_edge = instance.left_edge_type();
  //   proposed_right_edge = instance.right_edge_type();
  // }
  
  // Check spacing with adjacent instances on all rows the instance occupies
  for (int row_offset = 0; row_offset < instance_row_height; ++row_offset) {
    const double check_y = proposed_y + row_offset * row_height;
    
    // Check left neighbor
    for (double x = proposed_x - site_width; 
         x >= database_.die_rect().min_corner().x(); 
         x -= site_width) {
      const SiteId left_site_id = database_.site_id_by_position(Point(x, check_y));
      if (left_site_id == SiteId(UNDEFINED_ID)) break;
      
      const Site& left_site = database_.site(left_site_id);
      if (left_site.has_sub_instance()) {
        const SubInstanceId left_sub_id = left_site.sub_instance_id();
        const SubInstance& left_sub = database_.sub_instance(left_sub_id);
        const InstanceId left_instance_id = left_sub.instance_id();
        
        if (left_instance_id != instance_id) {
          const Instance& left_instance = database_.instance(left_instance_id);
					if (left_instance.is_fixed()) break;

          const double distance = proposed_x - (left_instance.position().x() + left_instance.width());
					
          const double required_spacing = database_.edge_type_spacing(
              left_instance.right_edge_type(), proposed_left_edge);
          
          if (distance < required_spacing) {
            return false; // Spacing violation
          }
          break; // Found the nearest left neighbor
        }
      }
    }
    
    // Check right neighbor
    for (double x = proposed_x + instance_width; 
         x < database_.die_rect().max_corner().x(); 
         x += site_width) {
      const SiteId right_site_id = database_.site_id_by_position(Point(x, check_y));
      if (right_site_id == SiteId(UNDEFINED_ID)) break;
      
      const Site& right_site = database_.site(right_site_id);
      if (right_site.has_sub_instance()) {
        const SubInstanceId right_sub_id = right_site.sub_instance_id();
        const SubInstance& right_sub = database_.sub_instance(right_sub_id);
        const InstanceId right_instance_id = right_sub.instance_id();
        
        if (right_instance_id != instance_id) {
          const Instance& right_instance = database_.instance(right_instance_id);
					if (right_instance.is_fixed()) break;

          const double distance = right_instance.position().x() - (proposed_x + instance_width);
          const double required_spacing = database_.edge_type_spacing(
              proposed_right_edge, right_instance.left_edge_type());
          
          if (distance < required_spacing) {
            return false; // Spacing violation
          }
          break; // Found the nearest right neighbor
        }
      }
    }
  }
  
  return true; // No spacing violations
}

bool Legalizer::CheckAndReportEdgeTypeViolations() {
  const double site_width = Site::width();
  const double row_height = Site::height();
  bool has_violations = false;
	int total_edge_vio_count = 0;
  
  for (int row_idx = 0; row_idx < database_.num_rows(); ++row_idx) {
    const RowId row_id(row_idx);
    const Row& row = database_.row(row_id);
    
    // Collect all instances on this row
    vector<pair<double, InstanceId>> instances_on_row;
    
    for (int i = 0; i < database_.num_instances(); ++i) {
      const InstanceId instance_id(i);
      const Instance& instance = database_.instance(instance_id);
      
      if (instance.is_fixed()) continue;
      
      // Check if instance occupies this row
      int instance_bottom_row = static_cast<int>(
          (instance.position().y() - database_.die_rect().min_corner().y()) / row_height);
      int instance_top_row = instance_bottom_row + instance.num_sub_instances() - 1;
      
      if (row_idx >= instance_bottom_row && row_idx <= instance_top_row) {
        instances_on_row.push_back(make_pair(instance.position().x(), instance_id));
      }
    }

		if (instances_on_row.size()==0) continue;
    
    // Sort by x position
    sort(instances_on_row.begin(), instances_on_row.end());
    
    // Check adjacent pairs
    for (int i = 0; i < instances_on_row.size() - 1; ++i) {
			const InstanceId left_id = instances_on_row[i].second;
      const InstanceId right_id = instances_on_row[i + 1].second;
      
      const Instance& left_inst = database_.instance(left_id);
      const Instance& right_inst = database_.instance(right_id);
			if (left_inst.is_fixed() || right_inst.is_fixed()) {
				continue;
			}
      
      double distance = right_inst.position().x() - 
                       (left_inst.position().x() + left_inst.width());
      double required_spacing = database_.edge_type_spacing(
          left_inst.right_edge_type(), right_inst.left_edge_type());
      
      if (distance < required_spacing) {
        // cout << "[HARD] Violate EdgeType spacing on row " << row_idx << ":" << endl;
        // cout << "  Left instance: " << left_inst.name() 
        //      << " (EdgeType " << left_inst.right_edge_type() << ")" << endl;
        // cout << "    Position: " << left_inst.position() << endl;
        // cout << "    Width: " << left_inst.width() << endl;
        // cout << "  Right instance: " << right_inst.name() 
        //      << " (EdgeType " << right_inst.left_edge_type() << ")" << endl;
        // cout << "    Position: " << right_inst.position() << endl;
        // cout << "  Actual distance: " << distance << endl;
        // cout << "  Required spacing: " << required_spacing << endl;
        // cout << "  Violation: " << (required_spacing - distance) << endl;
        has_violations = true;
				total_edge_vio_count++;
      }
    }
  }
	
	cout << "==== Total EdgeType spacing violations: " << total_edge_vio_count << endl;

	return has_violations;
}


void Legalizer::ClearInstanceSites(InstanceId instance_id) {
  const double site_width = Site::width();

  const Instance& instance = database_.instance(instance_id);
  const int instance_site_width =
      static_cast<int>(ceil(instance.width() / site_width));

  assert(instance.position().x() >= database_.die_rect().min_corner().x());
  assert(instance.position().x() + instance.width() <=
         database_.die_rect().max_corner().x());

  for (int i = 0; i < instance.num_sub_instances(); ++i) {
    const SubInstanceId sub_instance_id = instance.sub_instance_id(i);
    const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

    for (int j = 0; j < instance_site_width; ++j) {
      const SiteId site_id = database_.site_id_by_position(
          Point(sub_instance.position().x() + j * site_width,
                sub_instance.position().y()));
      Site& site = database_.site(site_id);

      assert(site.is_valid());
      assert(site.has_sub_instance());
      assert(site.sub_instance_id() == sub_instance_id);

      site.remove_sub_instance_id();
    }
  }
}

void Legalizer::FillInstanceSites(InstanceId instance_id) {
  const double site_width = Site::width();

  const Instance& instance = database_.instance(instance_id);
  const int instance_site_width =
      static_cast<int>(ceil(instance.width() / site_width));

  assert(instance.position().x() >= database_.die_rect().min_corner().x());
  assert(instance.position().x() + instance.width() <=
         database_.die_rect().max_corner().x());

  for (int i = 0; i < instance.num_sub_instances(); ++i) {
    const SubInstanceId sub_instance_id = instance.sub_instance_id(i);
    const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

    for (int j = 0; j < instance_site_width; ++j) {
      const SiteId site_id = database_.site_id_by_position(
          Point(sub_instance.position().x() + j * site_width,
                sub_instance.position().y()));
      Site& site = database_.site(site_id);

      assert(site.is_valid());
      assert(!site.has_sub_instance());
      assert(site.fence_region_id() == instance.fence_region_id());

      site.set_sub_instance_id(sub_instance_id);
    }
  }
}

vector<InstanceId> Legalizer::FindAdjacentInstances(InstanceId instance_id,
                                                    bool is_left,
                                                    double adjacent_threshold) {
  const double site_width = Site::width();

  const Instance& instance = database_.instance(instance_id);

  vector<InstanceId> adjacent_instance_ids;
  if (is_left) {
    vector<bool> is_instance_met_by_id(database_.num_instances(), false);
    for (int i = 0; i < instance.num_sub_instances(); ++i) {
      const SubInstanceId sub_instance_id(instance.sub_instance_id(i));
      const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      for (double x = sub_instance.position().x() - site_width;
           sub_instance.position().x() - x < adjacent_threshold &&
           x >= database_.die_rect().min_corner().x();
           x -= site_width) {
        const SiteId site_id(database_.site_id_by_position(
            Point(x, sub_instance.position().y())));
        const Site& site = database_.site(site_id);

        if (site.has_sub_instance()) {
          const SubInstanceId adjacent_sub_instance_id(site.sub_instance_id());
          const SubInstance& adjacent_sub_instance =
              database_.sub_instance(adjacent_sub_instance_id);
          const InstanceId adjacent_instance_id(
              adjacent_sub_instance.instance_id());

          if (!is_instance_met_by_id.at(adjacent_instance_id)) {
            adjacent_instance_ids.push_back(adjacent_instance_id);
            is_instance_met_by_id.at(adjacent_instance_id) = true;
          }

          break;
        }
      }
    }
  } else {
    vector<bool> is_instance_met_by_id(database_.num_instances(), false);
    for (int i = 0; i < instance.num_sub_instances(); ++i) {
      const SubInstanceId sub_instance_id(instance.sub_instance_id(i));
      const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      for (double x = sub_instance.position().x() + sub_instance.width();
           x - (sub_instance.position().x() + sub_instance.width()) <
               adjacent_threshold &&
           x <= database_.die_rect().max_corner().x() - site_width;
           x += site_width) {
        const SiteId site_id(database_.site_id_by_position(
            Point(x, sub_instance.position().y())));
        const Site& site = database_.site(site_id);

        if (site.has_sub_instance()) {
          const SubInstanceId adjacent_sub_instance_id(site.sub_instance_id());
          const SubInstance& adjacent_sub_instance =
              database_.sub_instance(adjacent_sub_instance_id);
          const InstanceId adjacent_instance_id(
              adjacent_sub_instance.instance_id());

          if (!is_instance_met_by_id.at(adjacent_instance_id)) {
            adjacent_instance_ids.push_back(adjacent_instance_id);
            is_instance_met_by_id.at(adjacent_instance_id) = true;
          }

          break;
        }
      }
    }
  }

  return adjacent_instance_ids;
}

bool Legalizer::TryPlaceInstance(InstanceId root_instance_id,
                                 double root_instance_new_x,
                                 double displacement_limit) {
  const double die_right_x = database_.die_rect().max_corner().x();
  const double site_width = Site::width();
  const Instance& root_instance = database_.instance(root_instance_id);

  map<InstanceId, double> instance_original_x_by_id;
  instance_original_x_by_id.insert(
      make_pair(root_instance_id, root_instance_new_x));

  stack<pair<InstanceId, double>> s;
  s.push(make_pair(root_instance_id, root_instance_new_x));

  bool is_instance_placeable = true;
  set<InstanceId> unplaceable_instance_ids;
  while (!s.empty()) {
    const auto& top = s.top();
    const InstanceId current_instance_id(top.first);
    const double current_instance_new_x = top.second;

    s.pop();

    Instance& current_instance = database_.instance(current_instance_id);
    const int current_instance_site_width =
        static_cast<int>(ceil(current_instance.width() / site_width));

    /* cout << "instance: " << current_instance.name() << " at " */
    /*      << current_instance.position() << " " << current_instance.width() */
    /*      << " X " << current_instance.height() << " " << current_instance_new_x */
    /*      << endl; */

    double incurred_displacement = 0.0;
    for (const auto& pair : instance_original_x_by_id) {
      const InstanceId instance_id(pair.first);
      const double instance_original_x = pair.second;
      Instance& instance = database_.instance(instance_id);
      incurred_displacement +=
          (abs(instance.position().x() - instance_original_x));
    }

    if (current_instance_new_x < database_.die_rect().min_corner().x() ||
        current_instance_new_x + current_instance.width() >
            database_.die_rect().max_corner().x() ||
        incurred_displacement > displacement_limit) {
      /* cout << "  not placeable" << endl; */
      is_instance_placeable = false;
      unplaceable_instance_ids.insert(current_instance_id);
      while (!s.empty()) {
        unplaceable_instance_ids.insert(s.top().first);
        s.pop();
      }
      break;
    }

    set<InstanceId> overlap_instance_ids;
    for (int i = 0; i < current_instance.num_sub_instances(); ++i) {
      const SubInstanceId sub_instance_id(current_instance.sub_instance_id(i));
      const SubInstance& sub_instance = database_.sub_instance(sub_instance_id);

      for (int j = 0; j < current_instance_site_width; ++j) {
        const SiteId site_id = database_.site_id_by_position(
            Point(current_instance_new_x + j * site_width,
                  sub_instance.position().y()));
        const Site& site = database_.site(site_id);

        if (!site.is_valid() ||
            site.fence_region_id() != current_instance.fence_region_id()) {
          /* cout << "  not placeable" << endl; */
          is_instance_placeable = false;
          unplaceable_instance_ids.insert(current_instance_id);
          while (!s.empty()) {
            unplaceable_instance_ids.insert(s.top().first);
            s.pop();
          }
          break;
        }

        if (site.has_sub_instance()) {
          const SubInstanceId overlap_sub_instance_id(site.sub_instance_id());
          const SubInstance& overlap_sub_instance =
              database_.sub_instance(overlap_sub_instance_id);
          const InstanceId overlap_instance_id(
              overlap_sub_instance.instance_id());
          Instance& overlap_instance = database_.instance(overlap_instance_id);

          if (overlap_instance_ids.count(overlap_instance_id) == 0) {
            overlap_instance_ids.insert(overlap_instance_id);

            /* cout << "  overlap instance: " << overlap_instance.name() << " at " */
            /*      << overlap_instance.position() << " " */
            /*      << overlap_instance.width() << " X " */
            /*      << overlap_instance.height() << endl; */

            double overlap_instance_new_x = die_right_x;
            if (ComputeManhattanDistanceBetweenPoints(
                    overlap_instance.position(),
                    Point(current_instance_new_x - overlap_instance.width(),
                          overlap_instance.position().y())) <
                ComputeManhattanDistanceBetweenPoints(
                    overlap_instance.position(),
                    Point(current_instance_new_x + current_instance.width(),
                          overlap_instance.position().y()))) {
              overlap_instance_new_x =
                  current_instance_new_x - overlap_instance.width();
            } else {
              overlap_instance_new_x =
                  current_instance_new_x + current_instance.width();
            }

            /* const double overlap_instance_new_x = */
            /*     current_instance_new_x - overlap_instance.width(); */

            if (overlap_instance_id != root_instance_id ||
                instance_original_x_by_id.count(overlap_instance_id) != 0) {
              /* cout << "  clear overlap instance" << endl; */
              ClearInstanceSites(overlap_instance_id);

              if (instance_original_x_by_id.count(overlap_instance_id) == 0) {
                instance_original_x_by_id.insert(make_pair(
                    overlap_instance_id, overlap_instance.position().x()));
              }
            }

            /* overlap_instance.set_position( */
            /*     Point(overlap_instance_new_x, overlap_instance.position().y())); */
            /* database_.UpdateInstanceSubInstancePositions(overlap_instance_id); */

            s.push(make_pair(overlap_instance_id, overlap_instance_new_x));
          }
        }
      }

      if (!is_instance_placeable) {
        break;
      }
    }

    if (!is_instance_placeable) {
      break;
    }

    /* incurred_displacement -= */
    /*     (abs(current_instance.position().x() - */
    /*          current_instance.global_placed_position().x())); */

    current_instance.set_position(
        Point(current_instance_new_x, current_instance.position().y()));
    database_.UpdateInstanceSubInstancePositions(current_instance_id);

    /* cout << "  fill current instance" << endl; */
    FillInstanceSites(current_instance_id);

    /* cout << "  incurred_displacement: " << incurred_displacement << endl; */
  }

  if (!is_instance_placeable) {
    /* cout << "  clear all sites" << endl; */
    for (const auto& pair : instance_original_x_by_id) {
      const InstanceId instance_id(pair.first);

      if (unplaceable_instance_ids.count(instance_id) == 0) {
        /* const Instance& instance = database_.instance(instance_id); */
        /* cout << "    instance: " << instance.name() << " at " */
        /*      << instance.position() << " " << instance.width() << " X " */
        /*      << instance.height() << endl; */
        ClearInstanceSites(instance_id);
      }
    }

    /* cout << "  recover all sites" << endl; */
    for (const auto& pair : instance_original_x_by_id) {
      const InstanceId instance_id(pair.first);
      const double instance_original_x = pair.second;
      Instance& instance = database_.instance(instance_id);

      instance.set_position(
          Point(instance_original_x, instance.position().y()));
      database_.UpdateInstanceSubInstancePositions(instance_id);

      if (instance_id != root_instance_id) {
        /* cout << "    instance: " << instance.name() << " at " */
        /*      << instance.position() << " " << instance.width() << " X " */
        /*      << instance.height() << endl; */
        FillInstanceSites(instance_id);
      }
    }

    /* Instance& root_instance = database_.instance(root_instance_id); */
    /* root_instance.set_position( */
    /*     Point(die_right_x, root_instance.position().y())); */
  }

  return is_instance_placeable;
}
