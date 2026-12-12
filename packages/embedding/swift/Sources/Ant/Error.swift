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
  public let isInterrupt: Bool
  public let isHeapLimitExceeded: Bool

  public init(_ message: String, kind: Kind = .error) {
    self.kind = kind
    self.message = message
    self.value = nil
    self.isInterrupt = false
    self.isHeapLimitExceeded = false
  }

  public init(throwing value: Value) {
    self.init(thrown: value)
  }

  init(thrown value: Value) {
    let js = value.core.enter()
    self.kind = .error
    self.message = value.core.describe(js, value.raw)
    self.value = value
    self.isInterrupt = Ant_Embed_IsInterrupt(value.raw)
    self.isHeapLimitExceeded = value.core.isHeapLimit(js, value.raw)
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
