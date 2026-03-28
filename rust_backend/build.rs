use std::env;
use std::path::PathBuf;

fn main() {
    // Получаем путь к корню проекта HFT (на уровень выше rust_backend)
    let manifest_dir = env::var("CARGO_MANIFEST_DIR").unwrap();
    let hft_root = PathBuf::from(&manifest_dir).parent().unwrap().to_path_buf();
    
    // Пути к файлам C++ ядра
    let hft_core_header = hft_root.join("hft_core.h");
    let hft_core_cpp = hft_root.join("hft_core.cpp");
    
    // Проверяем, что файлы существуют
    if !hft_core_header.exists() {
        panic!("hft_core.h не найден: {:?}", hft_core_header);
    }
    if !hft_core_cpp.exists() {
        panic!("hft_core.cpp не найден: {:?}", hft_core_cpp);
    }

    // Компилируем hft_core.cpp в объектный файл
    // Используем g++ из MinGW для совместимости с GNU-инструментами
    let mut cc_build = cc::Build::new();
    cc_build
        .cpp(true)
        .flag("-std=c++17")
        .flag("-O2")
        .flag("-march=native")
        .define("NDEBUG", None)
        .file(&hft_core_cpp);
    
    // Для Windows с MinGW
    #[cfg(all(windows, target_env = "gnu"))]
    {
        cc_build
            .flag("-static")
            .flag("-static-libgcc")
            .flag("-static-libstdc++");
    }
    
    cc_build.compile("hft_core");
    
    println!("cargo:rerun-if-changed={}", hft_core_header.display());
    println!("cargo:rerun-if-changed={}", hft_core_cpp.display());

    // Генерируем Rust bindings через bindgen
    let bindings = bindgen::Builder::default()
        .header(hft_core_header.to_str().unwrap())
        .parse_callbacks(Box::new(bindgen::CargoCallbacks::new()))
        .layout_tests(false)
        .derive_default(true)
        .default_enum_style(bindgen::EnumVariation::Rust { non_exhaustive: false })
        .generate()
        .expect("Не удалось сгенерировать bindings");

    // Записываем bindings в OUT_DIR
    let out_path = PathBuf::from(env::var("OUT_DIR").unwrap());
    bindings
        .write_to_file(out_path.join("bindings.rs"))
        .expect("Не удалось записать bindings");
}
