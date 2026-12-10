#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "sql_statement.hpp"

namespace db7::parser {
/** Base function parameter. */
struct BaseFunctionParameter {

public:
  // TODO(WAN): there used to be a FuncParamMode that was never used?

  /** Parameter data types. */
  enum class DataType {
    INT,
    INTEGER,
    TINYINT,
    SMALLINT,
    BIGINT,
    CHAR,
    DOUBLE,
    FLOAT,
    DECIMAL,
    VARCHAR,
    TEXT,
    BOOL,
    BOOLEAN
  };

  /** @param datatype data type of the parameter */
  explicit BaseFunctionParameter(DataType datatype) : datatype_(datatype) {}

  virtual ~BaseFunctionParameter() = default;

  /** @return data type of the parameter */
  DataType GetDataType() { return datatype_; }

private:
  const DataType datatype_;
};

/**
 * Function return type.
 */
struct ReturnType : BaseFunctionParameter {
  /** @param datatype data type of the parameter */
  explicit ReturnType(DataType datatype) : BaseFunctionParameter(datatype) {}
  ~ReturnType() override = default;
};

/** Function parameter. */
struct FuncParameter : BaseFunctionParameter {
  /**
   * @param datatype data type of the parameter
   * @param name name of the function parameter
   */
  FuncParameter(DataType datatype, Identifier name)
      : BaseFunctionParameter(datatype), name_(std::move(name)) {}
  ~FuncParameter() override = default;

  /** @return function parameter name, empty if the parameter has none */
  const Identifier &GetParamName() const { return name_; }

private:
  const Identifier name_;
};

/**
 * CreateFunctionStatement represents the sql "CREATE FUNCTION ...".
 */
class CreateFunctionStatement : public SQLStatement {

private:
  const bool replace_ = false;
  const Identifier func_name_;
  const Identifier namespace_name_;
  const std::unique_ptr<ReturnType> return_type_;
  const std::vector<std::string> func_body_;
  const std::vector<std::unique_ptr<FuncParameter>> func_parameters_;
  const PLType pl_type_;
  const AsType as_type_;

public:
  /**
   * @param replace true if it should be replacing the old definition
   * @param func_name function name
   * @param namespace_name schema of the function, empty if unqualified
   * @param func_body function body
   * @param return_type function return type
   * @param func_parameters function parameters
   * @param pl_type UDF language type
   * @param as_type executable or query string
   */
  CreateFunctionStatement(bool replace, Identifier func_name, Identifier namespace_name,
                          std::vector<std::string> func_body,
                          std::unique_ptr<ReturnType> return_type,
                          std::vector<std::unique_ptr<FuncParameter>> func_parameters,
                          PLType pl_type, AsType as_type)
      : SQLStatement(StatementType::CREATE_FUNC), replace_(replace),
        func_name_(std::move(func_name)), namespace_name_(std::move(namespace_name)),
        return_type_(std::move(return_type)),
        func_body_(std::move(func_body)), func_parameters_(std::move(func_parameters)),
        pl_type_(pl_type), as_type_(as_type) {}

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override { v->Visit(ManagedPointer(this)); }

  /**
   * @return true if this function should replace existing definitions
   */
  bool ShouldReplace() { return replace_; }

  /**
   * @return function name
   */
  const Identifier &GetFuncName() const { return func_name_; }

  /**
   * @return schema of the function, empty if unqualified
   */
  const Identifier &GetNamespaceName() const { return namespace_name_; }

  /**
   * @return return type
   */
  ManagedPointer<ReturnType> GetFuncReturnType() { return ManagedPointer(return_type_); }

  /**
   * @return function body
   */
  const std::vector<std::string> &GetFuncBody() const { return func_body_; }

  /**
   * @return function parameters
   */
  std::vector<ManagedPointer<FuncParameter>> GetFuncParameters() {
    std::vector<ManagedPointer<FuncParameter>> params;
    params.reserve(func_parameters_.size());
    for (const auto &param : func_parameters_) { params.emplace_back(ManagedPointer(param)); }
    return params;
  }

  /**
   * @return programming language type
   */
  PLType GetPLType() { return pl_type_; }

  /**
   * @return as type (executable or query string)
   */
  AsType GetAsType() { return as_type_; }
};

} // namespace db7::parser