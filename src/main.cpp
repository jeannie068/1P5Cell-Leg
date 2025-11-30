#include "legalizer/legalizer.hpp"
#include "legalizer/detailed.hpp"
#include "parser/parser.hpp"

#ifdef OMP
#include <omp.h>
#endif

#include <boost/program_options.hpp>

#include <fstream>
#include <iostream>

using namespace std;
namespace po = boost::program_options;

int main(int argc, char* argv[]) {
  // Parse command line arguments.

  po::options_description options("Options");

  // clang-format off
  options.add_options()
    ("help,h", "Print help messages")
    ("tech_lef", po::value<string>()->value_name("FILE")->required(), "Technology Specification")
    ("cell_lef", po::value<string>()->value_name("FILE")->required(), "Cell Library")
    ("input_def", po::value<string>()->value_name("FILE")->required(), "Global placement")
    ("placement_constraints", po::value<string>()->value_name("FILE")->required(), "Placement constraints")
    ("output_def", po::value<string>()->value_name("FILE")->required(), "Legalization result")
    ("cpu", po::value<int>()->value_name("NUM")->default_value(1), "# of CPUs")
    ("pgp", po::value<string>()->value_name("FILE"), "Plot global placement")
    ("plg", po::value<string>()->value_name("FILE"), "Plot legalization result")
    ;
  // clang-format on

  po::positional_options_description positional_options;
  positional_options.add("tech_lef", 1);
  positional_options.add("cell_lef", 1);
  positional_options.add("input_def", 1);
  positional_options.add("placement_constraints", 1);
  positional_options.add("output_def", 1);

  po::variables_map arguments;
  po::store(po::command_line_parser(argc, argv)
                .options(options)
                .positional(positional_options)
                .style(po::command_line_style::unix_style |
                       po::command_line_style::allow_long_disguise)
                .run(),
            arguments);

  if (argc == 1 || arguments.count("help")) {
    cout << "Usage:" << endl;
    cout << "  " << argv[0] << " [options] "
         << "<tech_lef> <cell_lef> <input_def> "
            "<placement_constraints> <output_def>"
         << endl;
    cout << options;
    return 0;
  }

  // Check if there is any error such as missing option.
  po::notify(arguments);

  const string tech_lef_name = arguments["tech_lef"].as<string>();
  const string cell_lef_name = arguments["cell_lef"].as<string>();
  const string global_placed_def_name = arguments["input_def"].as<string>();
  const string placement_constraints_name =
      arguments["placement_constraints"].as<string>();
  const string legalized_def_name = arguments["output_def"].as<string>();
  const int num_cpus = arguments["cpu"].as<int>();

#ifdef OMP
  omp_set_num_threads(num_cpus);
#endif

  // Parse all files into database.
  Database database;
  Parser parser(database, tech_lef_name, cell_lef_name, global_placed_def_name,
                placement_constraints_name);

  /* database.Print(); */
  database.Summary();
  // cout << string(18, '=') << " GP: CELL TYPE SUMMARY " << string(18, '=') << endl;
  // database.SummaryCellType();
  const long long gp_hpwl = database.ComputeTotalHpwl();

  cout << "draw GP result..." << endl;
  if (arguments.count("pgp") == 1) {
    const string plot_name = arguments["pgp"].as<string>();
    ofstream plot(plot_name);
    database.Plot(plot, "GP Result: HPWL(in m) = " 
                        + to_string(database.ComputeTotalHpwl() / database.convert_to_m()));
  }
  const double gp_hpwl_in_m = gp_hpwl / database.convert_to_m();
  cout << "Total HPWL after Global Placement (in m): " << gp_hpwl_in_m << endl;

  
  //only check whethether legal	
  Legalizer legalizer(database);
  legalizer.Legalize();
  
  // parser.OutputDef(global_placed_def_name, legalized_def_name);
  
  // //Detailed Placement
  // Detailed detailed(database);
  // detailed.PreDetailedPlacement();

  // cout << string(15, '=') << " Lg: CELL TYPE SUMMARY " << string(15, '=') << endl;
  // database.SummaryCellType();

  auto [total_displacement, site_displacement] = database.ComputeTotalDisplacement();
  const long long total_hpwl = database.ComputeTotalHpwl();
  const double total_displacement_in_m = total_displacement / database.convert_to_m();
  const double lg_hpwl_in_m = total_hpwl / database.convert_to_m();
  const double delta_hpwl_in_m = (total_hpwl - gp_hpwl) / database.convert_to_m();

  cout << "Total displacement after Legalization (in m):  " << total_displacement_in_m << endl;
  cout << "Total displacement after Legalization (in site):  " << site_displacement << endl;
  cout << "Total HPWL after Global Placement (in m): " << gp_hpwl_in_m << endl;
  cout << "HPWL after Legalization (in m): " << lg_hpwl_in_m << endl;
  cout << "Delta HPWL (in m): " << delta_hpwl_in_m << endl;
  
  // After Legalization
  if (arguments.count("plg") == 1) {
    const string plot_name = arguments["plg"].as<string>();
    ofstream plot(plot_name);
    database.Plot(plot,
                  "After Legalization: HPWL(in m)= " + to_string(lg_hpwl_in_m));
  }
  
  clock_t start,finish;
  double Runtime=0.0;
  start=clock();
  // detailed.PreSATMethod();
  finish=clock();
  Runtime=(double)(finish-start)/CLOCKS_PER_SEC;
  cout<<"===> Pre SAT Method Time: "<<Runtime<<"..."<<endl;
  cout<<"============================================================"<<endl;
  //system("cd");
  //system("cd final/open-wbo/open-wbo/");
  //system("./open-wbo ~/final/lsv/pre/input > ~/final/lsv/post/output");
  start=clock();
  // detailed.PostSATMethod();
  finish=clock();
  Runtime=(double)(finish-start)/CLOCKS_PER_SEC;
  cout<<"===> Post SAT Method Time: "<<Runtime<<"..."<<endl;
  cout<<"============================================================"<<endl;
  /*clock_t start,finish;
  double Runtime=0.0;
  start=clock();
  detailed.DPMethod();
  finish=clock();
  Runtime=(double)(finish-start)/CLOCKS_PER_SEC;
  cout<<"===> Dynamic Programming Time: "<<Runtime<<"..."<<endl;
  cout<<"============================================================"<<endl;*/
  //const string plot_name1 = arguments["pgp"].as<string>();

  // After Detailed Placement
  // if (arguments.count("plg") == 1) {
  //   const string plot_name = arguments["plg"].as<string>();
  //   ofstream plot(plot_name);
  //   database.Plot(plot, "After Detailed Placement: HPWL(in m) = " 
  //                 + to_string(database.ComputeTotalHpwl() / database.convert_to_m()));
  // }

  std::ofstream outfile("check_instance.txt");
  if (outfile.is_open()) {
    int indent_level = 0;
    const int indent_size = 2;
    for (int i = 0; i < database.instances_.size(); ++i) {
      const InstanceId instance_id(i);
      outfile << string(indent_level * indent_size, ' ') << "[" << instance_id << "]"
        << ":" << endl;
      ++indent_level;
      database.instances_[i].Print(outfile, indent_level);
      --indent_level;
    }
    outfile.close();
  }
  

  parser.OutputDef(global_placed_def_name, legalized_def_name);
  database.WriteVerilog("benchmarks/" + database.design_name() + "/placed.v");

  return 0;
}
