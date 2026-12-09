internal import CAnt
import Foundation

public struct AntError: Error, CustomStringConvertible, LocalizedError, @unchecked Sendable {
  @frozen
  public enum Kind: Sendable, Equatable {
    case error
    case type
    case syntax
    case reference
    case range

    var raw: ant_embed_error_t {
      switch self {
      case .error: ANT_EMBED_ERROR_GENERIC
      case .type: ANT_EMBED_ERROR_TYPE
      case .syntax: ANT_EMBED_ERROR_SYNTAX
      case .reference: ANT_EMBED_ERROR_REFERENCE
      case .range: ANT_EMBED_ERROR_RANGE
      }
    }
  }

  public let kind: Kind
  public let message: String
  public let value: Value?

  public init(_ message: String, kind: Kind = .error) {
    self.kind = kind
    self.message = message
    self.value = nil
  }

  public init(throwing value: Value) {
    self.init(thrown: value)
  }

  init(thrown value: Value) {
    let js = value.core.enter()
    self.kind = .error
    self.message = value.core.describe(js, value.raw)
    self.value = value
  }

  public static func typeError(_ message: String) -> AntError {
    AntError(message, kind: .type)
  }

  public static func rangeError(_ message: String) -> AntError {
    AntError(message, kind: .range)
  }

  public var isThrown: Bool {
    value != nil
  }

  public var description: String {
    message
  }

  public var errorDescription: String? {
    message
  }
}
